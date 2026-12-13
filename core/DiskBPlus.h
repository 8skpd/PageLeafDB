#pragma once
#include "PageStore.h"
#include "Value.h"
#include "../lib/DynamicArray.h"
#include <algorithm>
#include <cstdint>
#include <functional>
#include <optional>

namespace disk
{
    struct Key
    {
        Value value;
        uint64_t rid = 0;
    };
    inline bool less(const Key &a, const Key &b)
    {
        if (a.value == b.value)
            return a.rid < b.rid;
        return a.value < b.value;
    }
    inline bool equal(const Key &a, const Key &b) { return !less(a, b) && !less(b, a); }

    // Дисковое B+ дерево: во внутреннем узле ключ отделяет правого потомка.
    // Предел в 12 ключей гарантирует размещение узла в странице даже для строковых ключей по 256 байт.
    class BPlusTree
    {
        struct Node
        {
            bool leaf = true;
            uint32_t next = 0;
            DynamicArray<Key> keys;
            DynamicArray<uint64_t> links; // лист: адреса строк; внутренний узел: номера страниц потомков (ключей + 1)
        };
        PageStore &store_;
        uint32_t &root_;
        static constexpr size_t MAX_KEYS = 12;
        static constexpr uint32_t MAGIC = 0x32545042; // BPT2
        static void encode_key(Page &p, size_t &at, const Key &k)
        {
            p[at++] = static_cast<char>(k.value.data.index());
            if (k.value.is_int())
            {
                put<int32_t>(p.data() + at, std::get<int>(k.value.data));
                at += 4;
            }
            else if (k.value.is_double())
            {
                put<double>(p.data() + at, std::get<double>(k.value.data));
                at += 8;
            }
            else
            {
                const auto &s = std::get<std::string>(k.value.data);
                if (s.size() > 256)
                    throw db::SchemaViolation(__func__, "ключ индекса длиннее 256 байт");
                put<uint16_t>(p.data() + at, static_cast<uint16_t>(s.size()));
                at += 2;
                std::memcpy(p.data() + at, s.data(), s.size());
                at += s.size();
            }
            put<uint64_t>(p.data() + at, k.rid);
            at += 8;
        }
        static Key decode_key(const Page &p, size_t &at)
        {
            const uint8_t type = static_cast<uint8_t>(p[at++]);
            Key k;
            if (type == 0)
            {
                k.value = Value(static_cast<int>(get<int32_t>(p.data() + at)));
                at += 4;
            }
            else if (type == 1)
            {
                k.value = Value(get<double>(p.data() + at));
                at += 8;
            }
            else if (type == 2)
            {
                const auto n = get<uint16_t>(p.data() + at);
                at += 2;
                if (n > 256 || at + n > PAGE_SIZE)
                    throw db::CorruptData(__func__, "повреждён ключ");
                k.value = Value(std::string(p.data() + at, n));
                at += n;
            }
            else
                throw db::CorruptData(__func__, "повреждён тип ключа");
            k.rid = get<uint64_t>(p.data() + at);
            at += 8;
            return k;
        }
        Node read(uint32_t id) const
        {
            const Page p = store_.read(id);
            if (get<uint32_t>(p.data()) != MAGIC)
                throw db::CorruptData(__func__, "повреждён узел B+ дерева");
            Node n;
            n.leaf = p[4] != 0;
            const uint16_t count = get<uint16_t>(p.data() + 5);
            if (count > MAX_KEYS)
                throw db::CorruptData(__func__, "повреждено число ключей");
            n.next = get<uint32_t>(p.data() + 7);
            size_t at = 16;
            if (!n.leaf)
            {
                n.links.push_back(get<uint32_t>(p.data() + at));
                at += 4;
            }
            for (size_t i = 0; i < count; ++i)
            {
                n.keys.push_back(decode_key(p, at));
                n.links.push_back(n.leaf ? get<uint64_t>(p.data() + at) : get<uint32_t>(p.data() + at));
                at += n.leaf ? 8 : 4;
            }
            if (at > PAGE_SIZE)
                throw db::CorruptData(__func__, "повреждён узел B+ дерева");
            return n;
        }
        void write(uint32_t id, const Node &n)
        {
            Page p{};
            put<uint32_t>(p.data(), MAGIC);
            p[4] = n.leaf ? 1 : 0;
            put<uint16_t>(p.data() + 5, static_cast<uint16_t>(n.keys.size()));
            put<uint32_t>(p.data() + 7, n.next);
            size_t at = 16;
            if (!n.leaf)
            {
                put<uint32_t>(p.data() + at, static_cast<uint32_t>(n.links[0]));
                at += 4;
            }
            for (size_t i = 0; i < n.keys.size(); ++i)
            {
                encode_key(p, at, n.keys[i]);
                if (n.leaf)
                {
                    put<uint64_t>(p.data() + at, n.links[i]);
                    at += 8;
                }
                else
                {
                    put<uint32_t>(p.data() + at, static_cast<uint32_t>(n.links[i + 1]));
                    at += 4;
                }
            }
            if (at > PAGE_SIZE)
                throw db::StorageError(__func__, "узел B+ дерева переполнен");
            store_.write(id, p);
        }
        uint32_t new_node(const Node &n)
        {
            uint32_t id = store_.allocate();
            write(id, n);
            return id;
        }
        struct Split
        {
            Key separator;
            uint32_t right;
        };
        std::optional<Split> insert_at(uint32_t id, Key key)
        {
            Node n = read(id);
            if (n.leaf)
            {
                const auto it = std::lower_bound(n.keys.begin(), n.keys.end(), key, less);
                const size_t pos = it - n.keys.begin();
                n.keys.insert(pos, key);
                n.links.insert(pos, key.rid);
                if (n.keys.size() <= MAX_KEYS)
                {
                    write(id, n);
                    return {};
                }
                // Делим переполненный лист пополам и связываем его с новым листом.
                Node right;
                right.leaf = true;
                right.next = n.next;
                const size_t mid = n.keys.size() / 2;
                for (size_t i = mid; i < n.keys.size(); ++i)
                    right.keys.push_back(n.keys[i]);
                for (size_t i = mid; i < n.links.size(); ++i)
                    right.links.push_back(n.links[i]);
                n.keys.resize(mid);
                n.links.resize(mid);
                uint32_t right_id = new_node(right);
                n.next = right_id;
                write(id, n);
                return Split{right.keys.front(), right_id};
            }
            const size_t pos = std::upper_bound(n.keys.begin(), n.keys.end(), key, less) - n.keys.begin();
            const auto split = insert_at(static_cast<uint32_t>(n.links[pos]), key);
            if (!split)
                return {};
            n.keys.insert(pos, split->separator);
            n.links.insert(pos + 1, split->right);
            if (n.keys.size() <= MAX_KEYS)
            {
                write(id, n);
                return {};
            }
            const size_t mid = n.keys.size() / 2;
            // Средний ключ поднимается к родителю, а правые потомки переходят в новый узел.
            const Key promoted = n.keys[mid];
            Node right;
            right.leaf = false;
            for (size_t i = mid + 1; i < n.keys.size(); ++i)
                right.keys.push_back(n.keys[i]);
            for (size_t i = mid + 1; i < n.links.size(); ++i)
                right.links.push_back(n.links[i]);
            n.keys.resize(mid);
            n.links.resize(mid + 1);
            uint32_t right_id = new_node(right);
            write(id, n);
            return Split{promoted, right_id};
        }

    public:
        BPlusTree(PageStore &s, uint32_t &root) : store_(s), root_(root) {}
        void insert(const Value &value, uint64_t rid)
        {
            Key k{value, rid};
            if (root_ == UINT32_MAX)
            {
                Node n;
                n.keys.push_back(k);
                n.links.push_back(rid);
                root_ = new_node(n);
                return;
            }
            const auto split = insert_at(root_, k);
            if (split)
            {
                Node n;
                n.leaf = false;
                n.keys.push_back(split->separator);
                n.links = {root_, split->right};
                root_ = new_node(n);
            }
        }
        template <class F>
        void range(const Value &low, const Value &high, F callback) const
        {
            if (root_ == UINT32_MAX || high < low)
                return;
            Key start{low, 0};
            uint32_t id = root_;
            while (true)
            {
                Node n = read(id);
                if (n.leaf)
                {
                    // После первого листа идём по цепочке листьев до верхней границы диапазона.
                    while (true)
                    {
                        for (size_t i = 0; i < n.keys.size(); ++i)
                        {
                            if (less(n.keys[i], start))
                                continue;
                            if (high < n.keys[i].value)
                                return;
                            if (!callback(n.links[i]))
                                return;
                        }
                        if (n.next == 0)
                            return;
                        n = read(n.next);
                    }
                }
                size_t pos = std::upper_bound(n.keys.begin(), n.keys.end(), start, less) - n.keys.begin();
                id = static_cast<uint32_t>(n.links[pos]);
            }
        }
        template <class F>
        void equal_to(const Value &v, F callback) const { range(v, v, callback); }
    };
}
