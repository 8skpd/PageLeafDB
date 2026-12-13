#pragma once
#include "DiskBPlus.h"
#include "Row.h"
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <limits>
#include <memory>
#include <functional>

// Строки и узлы индексов лежат в одном файле страниц. В памяти остаются схема,
// описания индексов и кеш страниц.
class Table
{
public:
    struct IndexInfo
    {
        std::string name;
        size_t column = 0;
        bool unique = false;
        bool is_primary = false;
        uint32_t root = UINT32_MAX;
    };

private:
    static constexpr uint32_t DATA_MAGIC = 0x32544144; // Признак страницы со строками (DAT2).
    std::string name_, base_;
    Schema schema_;
    std::unique_ptr<disk::PageStore> store_;
    DynamicArray<IndexInfo> indexes_;
    uint32_t last_data_ = UINT32_MAX;
    uint64_t alive_ = 0;
    std::function<void(const DynamicArray<Value> &)> foreign_validator_;
    std::function<void(const Row &, const DynamicArray<Value> *)> reference_guard_;
    // Адрес строки: старшие биты — номер страницы, младшие 16 бит — номер ячейки.
    static uint64_t rid(uint32_t page, uint16_t slot) { return (uint64_t(page) << 16) | slot; }
    static uint32_t rid_page(uint64_t r) { return static_cast<uint32_t>(r >> 16); }
    static uint16_t rid_slot(uint64_t r) { return static_cast<uint16_t>(r); }
    static std::string encode(const DynamicArray<Value> &values, const Schema &schema)
    {
        // Старший бит длины ячейки отмечает новый формат: карта NULL перед данными.
        std::string out((schema.size() + 7) / 8, '\0');
        auto add = [&](const auto &x)
        { out.append(reinterpret_cast<const char *>(&x), sizeof x); };
        for (size_t i = 0; i < schema.size(); ++i)
        {
            if (values[i].is_null()) {
                out[i / 8] = static_cast<char>(static_cast<unsigned char>(out[i / 8]) | (1u << (i % 8)));
                continue;
            }
            if (schema[i].type == ColumnType::Int)
            {
                int32_t x = std::get<int>(values[i].data);
                add(x);
            }
            else if (schema[i].type == ColumnType::Double)
            {
                double x = std::get<double>(values[i].data);
                add(x);
            }
            else
            {
                const auto &s = std::get<std::string>(values[i].data);
                if (s.size() > 3000)
                    throw db::SchemaViolation(__func__, "строка длиннее 3000 байт");
                uint16_t n = static_cast<uint16_t>(s.size());
                add(n);
                out += s;
            }
        }
        if (out.size() > disk::PAGE_SIZE - 20)
            throw db::SchemaViolation(__func__, "запись не помещается в страницу");
        return out;
    }
    Row decode(const char *p, size_t n, bool has_null_map) const
    {
        const size_t map_size = has_null_map ? (schema_.size() + 7) / 8 : 0;
        if (n < map_size) throw db::CorruptData(__func__, "повреждена карта NULL");
        size_t at = map_size;
        DynamicArray<Value> values;
        auto take = [&](size_t count)
        { if(at+count>n) throw db::CorruptData(__func__, "повреждена запись"); const char* r=p+at; at+=count; return r; };
        for (size_t i = 0; i < schema_.size(); ++i)
        {
            if (has_null_map && (static_cast<unsigned char>(p[i / 8]) & (1u << (i % 8)))) {
                values.push_back(Value(nullptr));
                continue;
            }
            if (schema_[i].type == ColumnType::Int)
                values.push_back(Value(static_cast<int>(disk::get<int32_t>(take(4)))));
            else if (schema_[i].type == ColumnType::Double)
                values.push_back(Value(disk::get<double>(take(8))));
            else
            {
                uint16_t len = disk::get<uint16_t>(take(2));
                const char *s = take(len);
                values.push_back(Value(std::string(s, len)));
            }
        }
        return Row(std::move(values));
    }
    static disk::Page empty_data()
    {
        // Заголовок: тип страницы, число ячеек, начало и конец свободной области.
        // Ячейки растут от начала страницы, данные строк — от её конца.
        disk::Page p{};
        disk::put<uint32_t>(p.data(), DATA_MAGIC);
        disk::put<uint16_t>(p.data() + 4, 0);
        disk::put<uint16_t>(p.data() + 6, 10);
        disk::put<uint16_t>(p.data() + 8, disk::PAGE_SIZE);
        return p;
    }
    void save_meta() const
    {
        // Сначала сохраняем страницы, затем атомарно заменяем файл схемы и корней индексов.
        store_->flush();
        const std::string tmp = base_ + ".meta.tmp";
        std::ofstream f(tmp, std::ios::trunc);
        if (!f)
            throw db::StorageError(__func__, "не удалось записать метаданные");
        f << "PAGEDB4 " << std::quoted(name_) << ' ' << last_data_ << ' ' << alive_ << '\n';
        f << schema_.size() << '\n';
        for (size_t i = 0; i < schema_.size(); ++i)
            f << std::quoted(schema_[i].name) << ' ' << int(schema_[i].type) << ' ' << schema_[i].primary_key << ' ' << schema_[i].not_null << ' ' << std::quoted(schema_[i].references_table) << ' ' << std::quoted(schema_[i].references_column) << '\n';
        f << indexes_.size() << '\n';
        for (const auto &x : indexes_)
            f << std::quoted(x.name) << ' ' << x.column << ' ' << x.unique << ' ' << x.is_primary << ' ' << x.root << '\n';
        f.close();
        if (!f)
            throw db::StorageError(__func__, "ошибка записи метаданных");
        try
        {
            std::filesystem::rename(tmp, base_ + ".meta");
        }
        catch (const std::filesystem::filesystem_error &e)
        {
            throw db::StorageError(__func__, e.what());
        }
    }
    IndexInfo &index(const std::string &name)
    {
        for (auto &x : indexes_)
            if (x.name == name)
                return x;
        throw db::IndexNotFound(__func__, "индекс не найден: " + name);
    }
    const IndexInfo &index(const std::string &name) const
    {
        for (const auto &x : indexes_)
            if (x.name == name)
                return x;
        throw db::IndexNotFound(__func__, "индекс не найден: " + name);
    }
    void validate_values(const DynamicArray<Value> &values, std::optional<uint64_t> exclude = {}) const
    {
        if (values.size() != schema_.size())
            throw db::SchemaViolation(__func__, "неверное число значений");
        for (size_t i = 0; i < values.size(); ++i)
            check_type(i, values[i]);
        if (foreign_validator_) foreign_validator_(values);
        for (const auto &x : indexes_)
            if (x.unique && !values[x.column].is_null())
            {
                bool found = false;
                search_index(x.name, values[x.column], values[x.column],
                             [&](uint64_t id, const Row &)
                             {
                                 if (!exclude || id != *exclude)
                                 {
                                     found = true;
                                     return false;
                                 }
                                 return true;
                             });
                if (found)
                    throw db::UniqueViolation(__func__, "нарушена уникальность индекса " + x.name);
            }
        for (const auto &x : indexes_)
            if (values[x.column].is_string() && std::get<std::string>(values[x.column].data).size() > 256)
                throw db::SchemaViolation(__func__, "ключ индекса длиннее 256 байт");
        encode(values, schema_);
    }
    DynamicArray<Value> updated_values(uint64_t id, const DynamicArray<std::pair<size_t, Value>> &assignments) const
    {
        auto old = read(id);
        if (!old)
            throw db::RowNotFound(__func__, "запись не найдена");
        DynamicArray<Value> values;
        for (size_t i = 0; i < schema_.size(); ++i)
            values.push_back((*old)[i]);
        for (const auto &[column, value] : assignments)
            values[column] = value;
        return values;
    }
    uint64_t append_row(const DynamicArray<Value> &values, bool persist)
    {
        // Вставка только в последнюю страницу сохраняет адреса уже существующих строк.
        const std::string bytes = encode(values, schema_);
        disk::Page p;
        if (last_data_ == UINT32_MAX)
            last_data_ = store_->allocate(empty_data());
        p = store_->read(last_data_);
        uint16_t count = disk::get<uint16_t>(p.data() + 4), begin = disk::get<uint16_t>(p.data() + 6), end = disk::get<uint16_t>(p.data() + 8);
        if (size_t(end) - begin < bytes.size() + 4 || count == UINT16_MAX)
        {
            last_data_ = store_->allocate(empty_data());
            p = store_->read(last_data_);
            count = 0;
            end = disk::PAGE_SIZE;
        }
        end -= static_cast<uint16_t>(bytes.size());
        std::memcpy(p.data() + end, bytes.data(), bytes.size());
        const size_t at = 10 + size_t(count) * 4;
        disk::put<uint16_t>(p.data() + at, end);
        disk::put<uint16_t>(p.data() + at + 2, static_cast<uint16_t>(bytes.size()) | 0x8000u);
        disk::put<uint16_t>(p.data() + 4, count + 1);
        disk::put<uint16_t>(p.data() + 6, static_cast<uint16_t>(at + 4));
        disk::put<uint16_t>(p.data() + 8, end);
        store_->write(last_data_, p);
        const uint64_t id = rid(last_data_, count);
        for (auto &x : indexes_)
        {
            if (values[x.column].is_null()) continue;
            disk::BPlusTree tree(*store_, x.root);
            tree.insert(values[x.column], id);
        }
        ++alive_;
        if (persist) save_meta();
        return id;
    }

    void remove_row(uint64_t id, bool check_references)
    {
        auto old = read(id);
        if (!old) throw db::RowNotFound(__func__, "запись не найдена");
        if (check_references && reference_guard_) reference_guard_(*old, nullptr);
        auto p = store_->read(rid_page(id));
        size_t at = 10 + size_t(rid_slot(id)) * 4;
        disk::put<uint16_t>(p.data() + at + 2, 0);
        store_->write(rid_page(id), p);
        --alive_;
        save_meta();
        // Записи в листьях индекса остаются; при поиске проверяем, жива ли строка.
    }

public:
    Table(std::string name, Schema schema, std::string directory)
        : name_(std::move(name)), base_(directory + "/" + name_), schema_(std::move(schema)), store_(std::make_unique<disk::PageStore>(base_ + ".pages"))
    {
        int pk = schema_.primary_key_index();
        if (pk >= 0)
            indexes_.push_back({"pk_" + name_ + "_" + schema_[pk].name, static_cast<size_t>(pk), true, true, UINT32_MAX});
        save_meta();
    }
    Table(std::string name, std::string directory)
        : name_(std::move(name)), base_(directory + "/" + name_), store_(std::make_unique<disk::PageStore>(base_ + ".pages"))
    {
        std::ifstream f(base_ + ".meta");
        std::string magic, stored;
        f >> magic >> std::quoted(stored) >> last_data_ >> alive_;
        if (!f || (magic != "PAGEDB2" && magic != "PAGEDB3" && magic != "PAGEDB4") || stored != name_)
            throw db::CorruptData(__func__, "повреждены метаданные таблицы");
        size_t count;
        f >> count;
        for (size_t i = 0; i < count; ++i)
        {
            std::string n;
            int type;
            bool pk;
            f >> std::quoted(n) >> type >> pk;
            bool not_null = pk;
            if (magic != "PAGEDB2") f >> not_null;
            std::string ref_table, ref_column;
            if (magic == "PAGEDB4") f >> std::quoted(ref_table) >> std::quoted(ref_column);
            schema_.add_column({n, static_cast<ColumnType>(type), pk, not_null || pk, ref_table, ref_column});
        }
        f >> count;
        for (size_t i = 0; i < count; ++i)
        {
            IndexInfo x;
            f >> std::quoted(x.name) >> x.column >> x.unique >> x.is_primary >> x.root;
            indexes_.push_back(x);
        }
        if (!f)
            throw db::CorruptData(__func__, "повреждены метаданные индексов");
    }
    const std::string &name() const { return name_; }
    const Schema &schema() const { return schema_; }
    void set_reference_checks(std::function<void(const DynamicArray<Value> &)> foreign,
                              std::function<void(const Row &, const DynamicArray<Value> *)> guard)
    {
        foreign_validator_ = std::move(foreign);
        reference_guard_ = std::move(guard);
    }
    size_t alive_count() const { return alive_; }
    size_t index_count() const { return indexes_.size(); }
    bool has_index_on(size_t column) const
    {
        for (const auto &x : indexes_)
            if (x.column == column)
                return true;
        return false;
    }
    DynamicArray<IndexInfo> all_indexes() const { return indexes_; }
    const IndexInfo &index_info(const std::string &n) const { return index(n); }
    void check_type(size_t col, const Value &v) const
    {
        if (col >= schema_.size())
            throw db::ColumnNotFound(__func__, "неверный номер колонки");
        if (v.is_null()) {
            if (schema_[col].not_null || schema_[col].primary_key)
                throw db::SchemaViolation(__func__, "колонка " + schema_[col].name + " имеет ограничение NOT NULL");
            return;
        }
        if (!value_matches_type(schema_[col].type, v))
            throw db::TypeMismatch(__func__, "тип значения не соответствует колонке");
    }
    std::optional<Row> read(uint64_t id) const
    {
        const uint32_t page = rid_page(id);
        const uint16_t slot = rid_slot(id);
        const auto p = store_->read(page);
        if (disk::get<uint32_t>(p.data()) != DATA_MAGIC)
            throw db::CorruptData(__func__, "адрес не указывает на страницу данных");
        const uint16_t count = disk::get<uint16_t>(p.data() + 4);
        if (slot >= count)
            throw db::RowNotFound(__func__, "неверный номер записи");
        const size_t at = 10 + size_t(slot) * 4;
        const uint16_t off = disk::get<uint16_t>(p.data() + at);
        const uint16_t stored_len = disk::get<uint16_t>(p.data() + at + 2);
        if (stored_len == 0)
            return {};
        const uint16_t len = stored_len & 0x7fffu;
        if (size_t(off) + len > disk::PAGE_SIZE)
            throw db::CorruptData(__func__, "повреждён адрес записи");
        return decode(p.data() + off, len, (stored_len & 0x8000u) != 0);
    }
    template <class F>
    void scan(F callback) const
    {
        // Страницы индекса пропускаем; одновременно обрабатываем не более одной страницы строк.
        for (uint32_t page = 0; page < store_->page_count(); ++page)
        {
            auto p = store_->read(page);
            if (disk::get<uint32_t>(p.data()) != DATA_MAGIC)
                continue;
            uint16_t count = disk::get<uint16_t>(p.data() + 4);
            for (uint16_t slot = 0; slot < count; ++slot)
            {
                size_t at = 10 + size_t(slot) * 4;
                uint16_t off = disk::get<uint16_t>(p.data() + at), stored_len = disk::get<uint16_t>(p.data() + at + 2);
                if (stored_len && !callback(rid(page, slot), decode(p.data() + off, stored_len & 0x7fffu, (stored_len & 0x8000u) != 0)))
                    return;
            }
        }
    }
    template <class F>
    void search(size_t column, const Value &lo, const Value &hi, F callback) const
    {
        if (lo.is_null() || hi.is_null())
            throw db::QueryError(__func__, "для поиска NULL используйте IS NULL");
        check_type(column, lo);
        check_type(column, hi);
        const IndexInfo *chosen = nullptr;
        for (const auto &x : indexes_)
            if (x.column == column)
            {
                chosen = &x;
                break;
            }
        if (chosen)
        {
            uint32_t root = chosen->root;
            disk::BPlusTree tree(*store_, root);
            tree.range(lo, hi, [&](uint64_t id)
                       {
                auto row=read(id);
                return !row || row->operator[](column).is_null() || row->operator[](column)<lo || hi<row->operator[](column) || callback(id,*row); });
        }
        else
            scan([&](uint64_t id, const Row &row)
                 { const Value& v=row[column]; return (v.is_null() || v<lo || hi<v) ? true : callback(id,row); });
    }
    void search_index(const std::string &n, const Value &lo, const Value &hi, const std::function<bool(uint64_t, const Row &)> &cb) const
    {
        if (lo.is_null() || hi.is_null())
            throw db::QueryError(__func__, "для поиска NULL используйте IS NULL");
        const auto &x = index(n);
        check_type(x.column, lo);
        check_type(x.column, hi);
        uint32_t root = x.root;
        disk::BPlusTree tree(*store_, root);
        tree.range(lo, hi, [&](uint64_t id)
                   {
            auto row=read(id);
            return !row || row->operator[](x.column).is_null() || row->operator[](x.column)<lo || hi<row->operator[](x.column) || cb(id,*row); });
    }
    uint64_t insert(DynamicArray<Value> values)
    {
        validate_values(values);
        return append_row(values, true);
    }
    // Только для пакетной загрузки: вызывающий обязан вызвать flush() после группы вставок.
    uint64_t insert_bulk(DynamicArray<Value> values)
    {
        validate_values(values);
        return append_row(values, false);
    }
    void validate_update(uint64_t id, const DynamicArray<std::pair<size_t, Value>> &assignments) const
    {
        validate_values(updated_values(id, assignments), id);
    }
    uint64_t update(uint64_t id, const DynamicArray<std::pair<size_t, Value>> &assignments)
    {
        // Новая версия может быть длиннее старой: записываем её отдельно и помечаем старую удалённой.
        DynamicArray<Value> values = updated_values(id, assignments);
        validate_values(values, id);
        if (reference_guard_) {
            auto old = read(id);
            reference_guard_(*old, &values);
        }
        const uint64_t replacement = append_row(values, true);
        remove_row(id, false);
        return replacement;
    }
    void remove(uint64_t id)
    {
        remove_row(id, true);
    }
    void create_index(std::string n, std::string col, bool unique)
    {
        for (const auto &x : indexes_)
            if (x.name == n)
                throw db::IndexAlreadyExists(__func__, "индекс уже существует");
        const size_t c = schema_.column_index(col);
        IndexInfo x{std::move(n), c, unique, false, UINT32_MAX};
        disk::BPlusTree tree(*store_, x.root);
        std::optional<Value> prior;
        scan([&](uint64_t id, const Row &row)
             {
            if(row[c].is_null()) return true;
            if(row[c].is_string() && std::get<std::string>(row[c].data).size()>256) throw db::SchemaViolation(__func__, "ключ индекса длиннее 256 байт");
            if(unique) {
                bool found=false; tree.equal_to(row[c],[&](uint64_t other){if(read(other)) found=true; return !found;});
                if(found) throw db::UniqueViolation(__func__, "дубликат в уникальном индексе");
            }
            tree.insert(row[c],id); return true; });
        indexes_.push_back(std::move(x));
        save_meta();
    }
    void drop_index(const std::string &n)
    {
        for (size_t i = 0; i < indexes_.size(); ++i)
            if (indexes_[i].name == n)
            {
                if (indexes_[i].is_primary)
                    throw db::UnsupportedIndexOperation(__func__, "нельзя удалить первичный индекс");
                indexes_.erase(i);
                save_meta();
                return;
            }
        throw db::IndexNotFound(__func__, "индекс не найден");
    }
    void flush() const { save_meta(); }
};
