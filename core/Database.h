#pragma once
#include "Table.h"
#include <filesystem>
#include <map>
#include <memory>
#include <fstream>
#include <iterator>

class Database
{
    std::string directory_;
    std::map<std::string, std::unique_ptr<Table>> tables_;
    std::map<std::string, std::string> views_, procedures_;

    void validate_references(const std::string &name, const Schema &schema) const
    {
        for (size_t i = 0; i < schema.size(); ++i)
        {
            const auto &column = schema[i];
            if (column.references_table.empty()) continue;
            if (column.references_table == name)
                throw db::SchemaViolation(__func__, "ссылка таблицы на саму себя не поддерживается");
            const auto &parent = table(column.references_table).schema();
            if (!parent.has_column(column.references_column))
                throw db::SchemaViolation(__func__, "не найдена колонка внешнего ключа: " + column.references_column);
            const size_t key = parent.column_index(column.references_column);
            if (!parent[key].primary_key || parent[key].type != column.type)
                throw db::SchemaViolation(__func__, "внешний ключ должен ссылаться на первичный ключ того же типа");
        }
    }

    void attach_checks(const std::string &name)
    {
        table(name).set_reference_checks(
            [this, name](const DynamicArray<Value> &values)
            {
                const Schema &schema = table(name).schema();
                for (size_t i = 0; i < schema.size(); ++i)
                {
                    const auto &ref = schema[i];
                    if (ref.references_table.empty() || values[i].is_null()) continue;
                    const auto &parent = table(ref.references_table);
                    const size_t key = parent.schema().column_index(ref.references_column);
                    bool found = false;
                    parent.search(key, values[i], values[i], [&](uint64_t, const Row &)
                    { found = true; return false; });
                    if (!found) throw db::ForeignKeyViolation(__func__, "нет родительской строки для " + name + "." + ref.name);
                }
            },
            [this, name](const Row &old, const DynamicArray<Value> *replacement)
            {
                const Schema &parent = table(name).schema();
                for (const auto &[child_name, child] : tables_)
                {
                    const Schema &schema = child->schema();
                    for (size_t i = 0; i < schema.size(); ++i)
                    {
                        const auto &ref = schema[i];
                        if (ref.references_table != name) continue;
                        const size_t key = parent.column_index(ref.references_column);
                        if (replacement && old[key] == (*replacement)[key]) continue;
                        bool found = false;
                        child->search(i, old[key], old[key], [&](uint64_t, const Row &)
                        { found = true; return false; });
                        if (found) throw db::ForeignKeyViolation(__func__, "строка используется в таблице " + child_name);
                    }
                }
            });
    }

    void save_definition(const std::string &name, const std::string &sql, const char *suffix)
    {
        const std::string path = directory_ + "/" + name + suffix;
        const std::string tmp = path + ".tmp";
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out || !(out << sql)) throw db::StorageError(__func__, "не удалось записать определение");
        out.close();
        if (!out) throw db::StorageError(__func__, "ошибка записи определения");
        try { std::filesystem::rename(tmp, path); }
        catch (const std::filesystem::filesystem_error &e) { throw db::StorageError(__func__, e.what()); }
    }

public:
    explicit Database(std::string directory = "database") : directory_(std::move(directory))
    {
        try
        {
            std::filesystem::create_directories(directory_);
            for (const auto &e : std::filesystem::directory_iterator(directory_))
            {
                if (e.path().extension() == ".meta")
                {
                    std::string name = e.path().stem().string();
                    tables_.emplace(name, std::make_unique<Table>(name, directory_));
                }
                else if (e.path().extension() == ".view" || e.path().extension() == ".proc")
                {
                    std::ifstream in(e.path(), std::ios::binary);
                    if (!in) throw db::StorageError(__func__, "не удалось прочитать определение");
                    std::string sql((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
                    if (e.path().extension() == ".view") views_.emplace(e.path().stem().string(), sql);
                    else procedures_.emplace(e.path().stem().string(), sql);
                }
            }
        }
        catch (const std::filesystem::filesystem_error &e)
        {
            throw db::StorageError(__func__, e.what());
        }
        for (const auto &[name, table_ptr] : tables_) validate_references(name, table_ptr->schema());
        for (const auto &[name, table_ptr] : tables_) attach_checks(name);
    }
    void create_table(const std::string &name, Schema schema)
    {
        if (tables_.count(name) || views_.count(name))
            throw db::TableAlreadyExists(__func__, "таблица уже существует");
        if (name.empty() || name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") != std::string::npos)
            throw db::SchemaViolation(__func__, "недопустимое имя таблицы");
        validate_references(name, schema);
        tables_.emplace(name, std::make_unique<Table>(name, std::move(schema), directory_));
        attach_checks(name);
    }
    Table &table(const std::string &name)
    {
        auto it = tables_.find(name);
        if (it == tables_.end())
            throw db::TableNotFound(__func__, "таблица не найдена: " + name);
        return *it->second;
    }
    const Table &table(const std::string &name) const
    {
        auto it = tables_.find(name);
        if (it == tables_.end())
            throw db::TableNotFound(__func__, "таблица не найдена: " + name);
        return *it->second;
    }
    bool has_table(const std::string &name) const { return tables_.count(name); }
    bool has_view(const std::string &name) const { return views_.count(name); }
    const std::string &view(const std::string &name) const
    {
        auto it = views_.find(name);
        if (it == views_.end()) throw db::TableNotFound(__func__, "представление не найдено: " + name);
        return it->second;
    }
    const std::string &procedure(const std::string &name) const
    {
        auto it = procedures_.find(name);
        if (it == procedures_.end()) throw db::QueryError(__func__, "процедура не найдена: " + name);
        return it->second;
    }
    void create_view(const std::string &name, const std::string &sql)
    {
        if (tables_.count(name) || views_.count(name)) throw db::TableAlreadyExists(__func__, "имя уже занято: " + name);
        save_definition(name, sql, ".view");
        views_.emplace(name, sql);
    }
    void drop_view(const std::string &name)
    {
        if (!views_.count(name)) throw db::TableNotFound(__func__, "представление не найдено: " + name);
        try { std::filesystem::remove(directory_ + "/" + name + ".view"); }
        catch (const std::filesystem::filesystem_error &e) { throw db::StorageError(__func__, e.what()); }
        views_.erase(name);
    }
    void create_procedure(const std::string &name, const std::string &sql)
    {
        if (procedures_.count(name)) throw db::QueryError(__func__, "процедура уже существует: " + name);
        save_definition(name, sql, ".proc");
        procedures_.emplace(name, sql);
    }
    void drop_procedure(const std::string &name)
    {
        if (!procedures_.count(name)) throw db::QueryError(__func__, "процедура не найдена: " + name);
        try { std::filesystem::remove(directory_ + "/" + name + ".proc"); }
        catch (const std::filesystem::filesystem_error &e) { throw db::StorageError(__func__, e.what()); }
        procedures_.erase(name);
    }
    void drop_table(const std::string &name)
    {
        // Сначала закрываем таблицу и сбрасываем кеш, затем удаляем её файлы.
        table(name);
        for (const auto &[other_name, other] : tables_)
            for (size_t i = 0; i < other->schema().size(); ++i)
                if (other->schema()[i].references_table == name)
                    throw db::ForeignKeyViolation(__func__, "таблица используется внешним ключом: " + other_name);
        tables_.erase(name);
        try
        {
            std::filesystem::remove(directory_ + "/" + name + ".meta");
            std::filesystem::remove(directory_ + "/" + name + ".pages");
        }
        catch (const std::filesystem::filesystem_error &e)
        {
            throw db::StorageError(__func__, e.what());
        }
    }
    DynamicArray<std::string> table_names() const
    {
        DynamicArray<std::string> out;
        for (const auto &[name, t] : tables_)
            out.push_back(name);
        return out;
    }
    size_t table_count() const { return tables_.size(); }
};
