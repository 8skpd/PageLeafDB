#pragma once

#include <optional>
#include <string>
#include <variant>

#include "Row.h"     // Описания схемы и строки
#include "Value.h"   // Значение ячейки

// Структуры разобранных SQL-подобных запросов мини-СУБД.
// std::variant позволяет компилятору проверить обработку всех видов запросов.

// Операторы сравнения в условии WHERE
enum class CompareOp { Eq, Ne, Lt, Le, Gt, Ge };

inline const char* to_string(CompareOp op) {
    switch (op) {
        case CompareOp::Eq: return "=";
        case CompareOp::Ne: return "<>";
        case CompareOp::Lt: return "<";
        case CompareOp::Le: return "<=";
        case CompareOp::Gt: return ">";
        case CompareOp::Ge: return ">=";
    }
    return "?";
}

// Отдельные условия WHERE
struct ComparisonCondition {
    std::string column;
    CompareOp   op = CompareOp::Eq;
    Value       value;
};

struct BetweenCondition {
    std::string column;
    Value       lo;
    Value       hi;
};
struct NullCondition {
    std::string column;
    bool negate = false; // true для IS NOT NULL
};

// Условие: сравнение ИЛИ диапазон
using Condition = std::variant<ComparisonCondition, BetweenCondition, NullCondition>;

// WHERE объединяет условия через AND
struct WhereClause {
    DynamicArray<Condition> conditions;
};

// Команды изменения структуры базы
struct CreateTableQuery {
    std::string table_name;
    Schema      schema;
};

struct CreateIndexQuery {
    std::string index_name;
    std::string table_name;
    std::string column_name;
    bool        unique = false;
};

struct DropIndexQuery {
    std::string index_name;
    std::string table_name;
};
struct DropTableQuery { std::string table_name; };

struct Assignment { std::string column; Value value; };
struct UpdateQuery {
    std::string table_name;
    DynamicArray<Assignment> assignments;
    std::optional<WhereClause> where;
};

// Команды изменения строк
struct InsertQuery {
    std::string         table_name;
    DynamicArray<Value> values;
};

struct DeleteQuery {
    std::string                table_name;
    std::optional<WhereClause> where;   // пусто = удалить все живые строки
};

// чтение
enum class JoinType { Inner, Left, Right, Full };
struct JoinClause {
    std::string right_table;
    std::string left_column;
    std::string right_column;
    JoinType type = JoinType::Inner;
};
struct CreateViewQuery { std::string name; std::string sql; };
struct DropViewQuery { std::string name; };
struct CreateProcedureQuery { std::string name; std::string sql; };
struct DropProcedureQuery { std::string name; };
struct CallQuery { std::string name; };
struct SelectQuery {
    std::string                table_name;
    bool                       all_columns = true;
    DynamicArray<std::string>  columns;        // используется, если !all_columns
    std::optional<WhereClause> where;
    std::optional<std::string> force_index;   // WITH INDEX(name)
    std::optional<size_t>      limit;         // LIMIT n
    size_t                     offset = 0;    // OFFSET n: пропустить n подходящих строк
    std::optional<JoinClause>  join;
};

// служебные
struct ShowTablesQuery {};
struct ShowErQuery {};
struct ShowIndexesQuery { std::string table_name; };
struct DescribeQuery    { std::string table_name; };

// генерация тестовых данных
enum class DataOrder { SortedAsc, SortedDesc, Random };

inline const char* to_string(DataOrder o) {
    switch (o) {
        case DataOrder::SortedAsc:  return "SORTED ASC";
        case DataOrder::SortedDesc: return "SORTED DESC";
        case DataOrder::Random:     return "RANDOM";
    }
    return "?";
}

struct GenerateQuery {
    std::string table_name;
    std::string column_name;
    size_t      count = 0;
    DataOrder   order = DataOrder::Random;
};

// Измерение выполнения вложенной команды; текст разбирается отдельным проходом парсера.
struct BenchmarkQuery { std::string sql; };

// Команды интерактивной консоли
struct HelpQuery {};
struct ExitQuery {};

// Запрос
using Query = std::variant<
    CreateTableQuery,
    CreateIndexQuery,
    DropIndexQuery,
    DropTableQuery,
    CreateViewQuery,
    DropViewQuery,
    CreateProcedureQuery,
    DropProcedureQuery,
    CallQuery,
    InsertQuery,
    UpdateQuery,
    DeleteQuery,
    SelectQuery,
    ShowTablesQuery,
    ShowErQuery,
    ShowIndexesQuery,
    DescribeQuery,
    GenerateQuery,
    BenchmarkQuery,
    HelpQuery,
    ExitQuery>;

// Вспомогательная структура для обработки вариантов запроса через std::visit
template <class... Ts>
struct Overload : Ts... {
    using Ts::operator()...;
};
template <class... Ts>
Overload(Ts...) -> Overload<Ts...>;

// Результат выполнения запроса
struct QueryResult {
    bool        ok = true;
    bool        stop = false;
    std::string message;             // Сообщение о результате команды
    size_t      affected_rows = 0;   // Число затронутых строк

    Schema            schema;        // для SELECT / DESCRIBE / SHOW
    DynamicArray<Row> rows;

};
