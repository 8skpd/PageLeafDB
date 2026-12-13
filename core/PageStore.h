#pragma once
#include <array>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <list>
#include "DbExceptions.h"
#include <string>

namespace disk
{
    // Все страницы имеют одинаковый размер; номер страницы задаёт её смещение в файле.
    constexpr size_t PAGE_SIZE = 4096;
    using Page = std::array<char, PAGE_SIZE>;

    template <class T>
    T get(const char *p)
    {
        T x;
        std::memcpy(&x, p, sizeof x);
        return x;
    }
    template <class T>
    void put(char *p, T x) { std::memcpy(p, &x, sizeof x); }

    // Общий LRU-кеш для строк и узлов индекса: в памяти не более 16 страниц.
    class PageStore
    {
        // Изменённая страница записывается в файл при вытеснении или flush().
        struct Frame
        {
            uint32_t id;
            Page page;
            bool dirty;
        };
        std::string path_;
        mutable std::fstream file_;
        mutable std::list<Frame> cache_;
        uint32_t pages_ = 0;
        static constexpr size_t CAPACITY = 16;
        void write_frame(const Frame &f) const
        {
            if (!f.dirty)
                return;
            file_.clear();
            file_.seekp(uint64_t(f.id) * PAGE_SIZE);
            file_.write(f.page.data(), PAGE_SIZE);
            if (!file_)
                throw db::StorageError(__func__, "ошибка записи страницы");
        }
        Frame &frame(uint32_t id) const
        {
            if (id >= pages_)
                throw db::CorruptData(__func__, "неверный номер страницы");
            for (auto it = cache_.begin(); it != cache_.end(); ++it)
            {
                if (it->id == id)
                {
                    cache_.splice(cache_.begin(), cache_, it);
                    return cache_.front();
                }
            }
            if (cache_.size() == CAPACITY)
            {
                // Освобождаем место для запрошенной страницы.
                write_frame(cache_.back());
                cache_.pop_back();
            }
            Frame f{id, {}, false};
            file_.clear();
            file_.seekg(uint64_t(id) * PAGE_SIZE);
            file_.read(f.page.data(), PAGE_SIZE);
            if (!file_)
                throw db::StorageError(__func__, "ошибка чтения страницы");
            cache_.push_front(std::move(f));
            return cache_.front();
        }

    public:
        explicit PageStore(std::string path) : path_(std::move(path))
        {
            try
            {
                if (!std::filesystem::exists(path_))
                {
                    std::ofstream create(path_, std::ios::binary);
                    if (!create)
                        throw db::StorageError(__func__, "не удалось создать файл страниц");
                }
                const auto bytes = std::filesystem::file_size(path_);
                if (bytes % PAGE_SIZE)
                    throw db::CorruptData(__func__, "повреждён размер файла страниц");
                pages_ = static_cast<uint32_t>(bytes / PAGE_SIZE);
                file_.open(path_, std::ios::in | std::ios::out | std::ios::binary);
                if (!file_)
                    throw db::StorageError(__func__, "не удалось открыть файл страниц");
            }
            catch (const std::filesystem::filesystem_error &e)
            {
                throw db::StorageError(__func__, e.what());
            }
        }
        ~PageStore()
        {
            // Из деструктора нельзя передать ошибку записи вызывающему коду.
            try
            {
                flush();
            }
            catch (...)
            {
            }
        }
        uint32_t page_count() const { return pages_; }
        Page read(uint32_t id) const { return frame(id).page; }
        void write(uint32_t id, const Page &page)
        {
            auto &f = frame(id);
            f.page = page;
            f.dirty = true;
        }
        uint32_t allocate(const Page &page = {})
        {
            // Новая страница всегда добавляется в конец файла; номера не переиспользуются.
            const uint32_t id = pages_++;
            file_.clear();
            file_.seekp(uint64_t(id) * PAGE_SIZE);
            file_.write(page.data(), PAGE_SIZE);
            if (!file_)
                throw db::StorageError(__func__, "ошибка выделения страницы");
            if (cache_.size() == CAPACITY)
            {
                write_frame(cache_.back());
                cache_.pop_back();
            }
            cache_.push_front({id, page, false});
            return id;
        }
        void flush() const
        {
            for (const auto &f : cache_)
                write_frame(f);
            for (auto &f : cache_)
                f.dirty = false;
            file_.flush();
        }
    };
}
