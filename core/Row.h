#pragma once
#include "Value.h"
#include "DbExceptions.h"
#include "lib/DynamicArray.h"
#include <string>

enum class ColumnType
{
    Int,
    Double,
    String
};

inline bool value_matches_type(ColumnType t, const Value &v)
{
    switch (t)
    {
    case ColumnType::Int:
        return v.is_int();
    case ColumnType::Double:
        return v.is_double();
    case ColumnType::String:
        return v.is_string();
    }
    return false;
}

struct ColumnDef
{
    std::string name;
    ColumnType type = ColumnType::Int;
    bool primary_key = false;
    bool not_null = false;
    std::string references_table;
    std::string references_column;
    ColumnDef() = default;
    ColumnDef(std::string n, ColumnType t, bool pk = false, bool required = false,
              std::string parent = {}, std::string key = {})
        : name(std::move(n)), type(t), primary_key(pk), not_null(required),
          references_table(std::move(parent)), references_column(std::move(key)) {}
};

// Схема таблицы: имена колонок фиксированы при CREATE TABLE
class Schema
{
private:
    DynamicArray<ColumnDef> columns_;

public:
    void add_column(const ColumnDef &col)
    {
        if (has_column(col.name))
        {
            throw db::ColumnAlreadyExists(__func__);
        }
        columns_.push_back(col);
    }

    size_t size() const { return columns_.size(); }

    const ColumnDef &operator[](size_t i) const { return columns_[i]; }

    bool has_column(const std::string &name) const
    {
        for (size_t i = 0; i < columns_.size(); ++i)
        {
            if (columns_[i].name == name)
                return true;
        }
        return false;
    }

    size_t column_index(const std::string &name) const
    {
        for (size_t i = 0; i < columns_.size(); ++i)
        {
            if (columns_[i].name == name)
                return i;
        }
        throw db::ColumnNotFound(__func__);
    }

    // -1, если первичного ключа нет
    int primary_key_index() const
    {
        for (size_t i = 0; i < columns_.size(); ++i)
        {
            if (columns_[i].primary_key)
                return static_cast<int>(i);
        }
        return -1;
    }
};

// Строка хранит значения в порядке колонок схемы.
// При чтении с диска признак удаления проверяется в ячейке страницы.
class Row
{
private:
    DynamicArray<Value> values_;
    bool deleted_ = false;

public:
    Row() = default;
    explicit Row(DynamicArray<Value> v) : values_(std::move(v)) {}

    size_t size() const { return values_.size(); }

    const Value &operator[](size_t i) const { return values_[i]; }
    Value &operator[](size_t i) { return values_[i]; }

    bool is_deleted() const { return deleted_; }
    void mark_deleted() { deleted_ = true; }
};
