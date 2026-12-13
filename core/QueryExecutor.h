#pragma once
#include "Database.h"
#include "Query.h"
#include "SQLParser.h"
#include <algorithm>
#include <chrono>
#include <iomanip>
#include <functional>
#include <random>
#include <sstream>

class QueryExecutor
{
    Database &db_;
    std::mt19937 rng_{2026};
    size_t view_depth_ = 0;
    struct JoinRun
    {
        Schema schema;
        size_t count;
        std::string method;
    };
    static std::string single_column(const Table &t, const std::string &name)
    {
        const auto dot = name.find('.');
        if (dot == std::string::npos)
            return name;
        if (name.substr(0, dot) != t.name())
            throw db::TableNotFound(__func__, "неизвестная таблица в имени колонки: " + name);
        return name.substr(dot + 1);
    }
    static std::string resolve_join_name(const std::string &name,
                                         const Table &left, const Table &right)
    {
        const auto dot = name.find('.');
        if (dot != std::string::npos)
        {
            const auto table = name.substr(0, dot), column = name.substr(dot + 1);
            if (table == left.name())
            {
                left.schema().column_index(column);
                return name;
            }
            if (table == right.name())
            {
                right.schema().column_index(column);
                return name;
            }
            throw db::TableNotFound(__func__, "неизвестная таблица в имени колонки: " + name);
        }
        const bool in_left = left.schema().has_column(name), in_right = right.schema().has_column(name);
        if (in_left && in_right)
            throw db::QueryError(__func__, "неоднозначная колонка: " + name);
        if (in_left)
            return left.name() + "." + name;
        if (in_right)
            return right.name() + "." + name;
        throw db::ColumnNotFound(__func__, "колонка не найдена: " + name);
    }
    template <class F>
    JoinRun each_join(const SelectQuery &q, F emit) const
    {
        // Для каждой строки слева ищем совпадения справа: через индекс, если он есть.
        const Table &left = db_.table(q.table_name);
        const Table &right = db_.table(q.join->right_table);
        if (left.name() == right.name())
            throw db::QueryError(__func__, "самосоединение требует псевдонимов и пока не поддерживается");
        const size_t lc = left.schema().column_index(q.join->left_column);
        const size_t rc = right.schema().column_index(q.join->right_column);
        if (left.schema()[lc].type != right.schema()[rc].type)
            throw db::TypeMismatch(__func__, "типы колонок JOIN ON не совпадают");
        if (q.force_index)
        {
            const auto &idx = right.index_info(*q.force_index);
            if (idx.column != rc)
                throw db::UnsupportedIndexOperation(__func__, "WITH INDEX должен указывать индекс правой колонки JOIN ON");
        }
        Schema joined_schema;
        for (size_t i = 0; i < left.schema().size(); ++i)
        {
            auto col = left.schema()[i];
            col.name = left.name() + "." + col.name;
            joined_schema.add_column(col);
        }
        for (size_t i = 0; i < right.schema().size(); ++i)
        {
            auto col = right.schema()[i];
            col.name = right.name() + "." + col.name;
            joined_schema.add_column(col);
        }
        Schema result_schema;
        DynamicArray<size_t> projection;
        if (q.all_columns)
        {
            result_schema = joined_schema;
            for (size_t i = 0; i < joined_schema.size(); ++i)
                projection.push_back(i);
        }
        else
        {
            for (const auto &name : q.columns)
            {
                const size_t col = joined_schema.column_index(resolve_join_name(name, left, right));
                projection.push_back(col);
                result_schema.add_column(joined_schema[col]);
            }
        }
        // После добавления префиксов имена колонок в WHERE однозначны для обеих таблиц.
        std::optional<WhereClause> where = q.where;
        if (where)
            for (auto &cond : where->conditions)
            {
                std::visit([&](auto &c)
                           {
                c.column=resolve_join_name(c.column,left,right);
                const auto col=joined_schema.column_index(c.column);
                if constexpr(std::is_same_v<std::decay_t<decltype(c)>,ComparisonCondition>) {
                    if(!value_matches_type(joined_schema[col].type,c.value)) throw db::TypeMismatch(__func__, "тип WHERE не совпадает с колонкой");
                } else if constexpr(std::is_same_v<std::decay_t<decltype(c)>,BetweenCondition>)
                if(!value_matches_type(joined_schema[col].type,c.lo) ||
                          !value_matches_type(joined_schema[col].type,c.hi)) {
                    throw db::TypeMismatch(__func__, "тип WHERE не совпадает с колонкой");
                } }, cond);
            }
        size_t count = 0;
        size_t seen = 0;
        bool keep_going = true;
        if (q.limit && *q.limit == 0)
            return {result_schema, 0, right.has_index_on(rc) ? "INDEX NESTED LOOP" : "NESTED LOOP"};
        // Пустая половина внешнего соединения представлена NULL только в результате.
        auto output_pair = [&](const Row *lrow, const Row *rrow) {
                DynamicArray<Value> all;
                for(size_t i=0;i<left.schema().size();++i) all.push_back(lrow ? (*lrow)[i] : Value(nullptr));
                for(size_t i=0;i<right.schema().size();++i) all.push_back(rrow ? (*rrow)[i] : Value(nullptr));
                Row combined(std::move(all));
                if(where) for(const auto& cond:where->conditions)
                    if(!matches(combined,joined_schema,cond)) return true;
                if (seen++ < q.offset) return true;
                DynamicArray<Value> selected;
                for(size_t col:projection) selected.push_back(combined[col]);
                emit(result_schema,Row(std::move(selected)));
                ++count;
                if(q.limit && count>=*q.limit) keep_going=false;
                return keep_going;
        };
        left.scan([&](uint64_t, const Row &lrow)
                  {
            bool matched=false;
            auto visit_right=[&](uint64_t,const Row& rrow){ matched=true; return output_pair(&lrow,&rrow); };
            const Value& key=lrow[lc];
            if(!key.is_null()) {
                if(q.force_index) right.search_index(*q.force_index,key,key,visit_right);
                else right.search(rc,key,key,visit_right);
            }
            if(!matched && keep_going && (q.join->type==JoinType::Left || q.join->type==JoinType::Full))
                output_pair(&lrow,nullptr);
            return keep_going; });
        if (keep_going && (q.join->type==JoinType::Right || q.join->type==JoinType::Full))
            right.scan([&](uint64_t,const Row& rrow){
                bool matched=false;
                // Повторный поиск не хранит множество адресов всех совпадений в ОЗУ.
                if(!rrow[rc].is_null())
                    left.search(lc,rrow[rc],rrow[rc],[&](uint64_t,const Row&){matched=true;return false;});
                if(!matched) output_pair(nullptr,&rrow);
                return keep_going;
            });
        return {result_schema, count, right.has_index_on(rc) ? "INDEX NESTED LOOP" : "NESTED LOOP"};
    }
    static bool matches(const Row &row, const Schema &schema, const Condition &condition)
    {
        return std::visit(Overload{[&](const ComparisonCondition &c)
                                   {
                                       const Value &v = row[schema.column_index(c.column)];
                                       if (v.is_null()) return false;
                                       switch (c.op)
                                       {
                                       case CompareOp::Eq:
                                           return v == c.value;
                                       case CompareOp::Ne:
                                           return !(v == c.value);
                                       case CompareOp::Lt:
                                           return v < c.value;
                                       case CompareOp::Le:
                                           return !(c.value < v);
                                       case CompareOp::Gt:
                                           return c.value < v;
                                       case CompareOp::Ge:
                                           return !(v < c.value);
                                       }
                                       return false;
                                   },
                                   [&](const BetweenCondition &c)
                                   { const Value& v=row[schema.column_index(c.column)]; return !v.is_null() && !(v<c.lo) && !(c.hi<v); },
                                   [&](const NullCondition &c)
                                   { const bool is_null=row[schema.column_index(c.column)].is_null(); return c.negate ? !is_null : is_null; }},
                          condition);
    }
    static void validate(const Table &t, const WhereClause &w)
    {
        for (const auto &c : w.conditions)
            std::visit(Overload{[&](const ComparisonCondition &x)
                                { t.check_type(t.schema().column_index(x.column), x.value); },
                                [&](const BetweenCondition &x)
                                {size_t col=t.schema().column_index(x.column);t.check_type(col,x.lo);t.check_type(col,x.hi); },
                                [&](const NullCondition &x)
                                { t.schema().column_index(x.column); }},
                       c);
    }
    template <class F>
    static void candidates(const Table &t, const std::optional<WhereClause> &where, const std::optional<std::string> &forced, F callback, std::string *method = nullptr)
    {
        // Индекс применим к первому условию '=' или BETWEEN; остальные проверяются по строке.
        if (method)
            *method = "LINEAR";
        if (!where || where->conditions.empty())
        {
            t.scan(callback);
            return;
        }
        WhereClause w = *where;
        for (auto &cond : w.conditions)
            std::visit([&](auto &c)
                       { c.column = single_column(t, c.column); }, cond);
        validate(t, w);
        const Condition &first = w.conditions[0];
        auto visit = [&](uint64_t id, const Row &row)
        {
            for (const auto &c : w.conditions)
                if (!matches(row, t.schema(), c))
                    return true;
            return callback(id, row);
        };
        bool indexed = false;
        Value lo, hi;
        size_t col = 0;
        if (auto *x = std::get_if<BetweenCondition>(&first))
        {
            col = t.schema().column_index(x->column);
            lo = x->lo;
            hi = x->hi;
            indexed = true;
        }
        else if (auto *x = std::get_if<ComparisonCondition>(&first); x && x->op == CompareOp::Eq)
        {
            col = t.schema().column_index(x->column);
            lo = hi = x->value;
            indexed = true;
        }
        if (forced)
        {
            const auto &info = t.index_info(*forced);
            if (!indexed || info.column != col)
                throw db::UnsupportedIndexOperation(__func__, "указанный индекс не подходит к первому условию");
            if (method)
                *method = "BTREE";
            t.search_index(*forced, lo, hi, visit);
            return;
        }
        if (indexed)
        {
            bool has = false;
            for (const auto &x : t.all_indexes())
                if (x.column == col)
                {
                    has = true;
                    break;
                }
            if (has)
            {
                if (method)
                    *method = "BTREE";
                t.search(col, lo, hi, visit);
                return;
            }
        }
        t.scan(visit);
    }
    QueryResult select(const SelectQuery &q)
    {
        if (db_.has_view(q.table_name))
        {
            QueryResult r;
            r.message = stream_select(q, [&](const Schema &schema, const Row &row) {
                r.schema = schema;
                r.rows.push_back(row);
                ++r.affected_rows;
            });
            return r;
        }
        if (q.join)
        {
            QueryResult r;
            const auto result = each_join(q, [&](const Schema &, const Row &row)
                                          { r.rows.push_back(row); });
            r.schema = result.schema;
            r.affected_rows = result.count;
            r.message = "строк: " + std::to_string(result.count) + ", метод поиска: " + result.method;
            return r;
        }
        const Table &t = db_.table(q.table_name);
        QueryResult r;
        DynamicArray<size_t> cols;
        if (q.all_columns)
        {
            r.schema = t.schema();
            for (size_t i = 0; i < t.schema().size(); ++i)
                cols.push_back(i);
        }
        else
            for (const auto &name : q.columns)
            {
                size_t c = t.schema().column_index(single_column(t, name));
                cols.push_back(c);
                r.schema.add_column(t.schema()[c]);
            }
        if (q.limit && *q.limit == 0) {
            r.message = "строк: 0, метод поиска: NO SCAN";
            return r;
        }
        std::string method;
        size_t seen = 0;
        candidates(t, q.where, q.force_index, [&](uint64_t, const Row &row)
                   {
            if(q.limit && r.rows.size()>=*q.limit) return false;
            if (seen++ < q.offset) return true;
            DynamicArray<Value> vals;for(size_t c:cols) vals.push_back(row[c]);
            r.rows.push_back(Row(std::move(vals)));
            return !q.limit || r.rows.size()<*q.limit; }, &method);
        r.affected_rows = r.rows.size();
        r.message = "строк: " + std::to_string(r.rows.size()) + ", метод поиска: " + method;
        return r;
    }
    QueryResult show_tables()
    {
        QueryResult r;
        r.schema.add_column({"name", ColumnType::String, false});
        r.schema.add_column({"rows", ColumnType::Int, false});
        r.schema.add_column({"indexes", ColumnType::Int, false});
        for (const auto &name : db_.table_names())
        {
            const auto &t = db_.table(name);
            DynamicArray<Value> v;
            v.push_back(Value(name));
            v.push_back(Value(static_cast<int>(t.alive_count())));
            v.push_back(Value(static_cast<int>(t.index_count())));
            r.rows.push_back(Row(std::move(v)));
        }
        r.message = "таблиц: " + std::to_string(r.rows.size());
        return r;
    }
    QueryResult show_indexes(const ShowIndexesQuery &q)
    {
        QueryResult r;
        r.schema.add_column({"index", ColumnType::String, false});
        r.schema.add_column({"table", ColumnType::String, false});
        r.schema.add_column({"column", ColumnType::String, false});
        r.schema.add_column({"type", ColumnType::String, false});
        r.schema.add_column({"unique", ColumnType::String, false});
        auto names = q.table_name.empty() ? db_.table_names() : DynamicArray<std::string>{};
        if (!q.table_name.empty())
            names.push_back(q.table_name);
        for (const auto &name : names)
        {
            const auto &t = db_.table(name);
            for (const auto &x : t.all_indexes())
            {
                DynamicArray<Value> v;
                v.push_back(Value(x.name));
                v.push_back(Value(name));
                v.push_back(Value(t.schema()[x.column].name));
                v.push_back(Value("BTREE"));
                v.push_back(Value(x.unique ? "yes" : "no"));
                r.rows.push_back(Row(std::move(v)));
            }
        }
        r.message = "индексов: " + std::to_string(r.rows.size());
        return r;
    }
    QueryResult describe(const DescribeQuery &q)
    {
        const auto &s = db_.table(q.table_name).schema();
        QueryResult r;
        r.schema.add_column({"column", ColumnType::String, false});
        r.schema.add_column({"type", ColumnType::String, false});
        r.schema.add_column({"primary", ColumnType::String, false});
        r.schema.add_column({"not_null", ColumnType::String, false});
        r.schema.add_column({"references", ColumnType::String, false});
        for (size_t i = 0; i < s.size(); ++i)
        {
            DynamicArray<Value> v;
            v.push_back(Value(s[i].name));
            v.push_back(Value(s[i].type == ColumnType::Int ? "INT" : s[i].type == ColumnType::Double ? "DOUBLE"
                                                                                                     : "STRING"));
            v.push_back(Value(s[i].primary_key ? "yes" : "no"));
            v.push_back(Value(s[i].not_null || s[i].primary_key ? "yes" : "no"));
            v.push_back(Value(s[i].references_table.empty() ? "" : s[i].references_table + "." + s[i].references_column));
            r.rows.push_back(Row(std::move(v)));
        }
        r.message = "колонок: " + std::to_string(s.size());
        return r;
    }

    QueryResult show_er()
    {
        QueryResult r;
        for (const char *name : {"table", "column", "type", "primary", "not_null", "references_table", "references_column"})
            r.schema.add_column({name, ColumnType::String, false});
        for (const auto &name : db_.table_names())
        {
            const auto &s = db_.table(name).schema();
            for (size_t i = 0; i < s.size(); ++i)
            {
                const auto &c = s[i];
                DynamicArray<Value> v;
                v.push_back(Value(name));
                v.push_back(Value(c.name));
                v.push_back(Value(c.type == ColumnType::Int ? "INT" : c.type == ColumnType::Double ? "DOUBLE" : "STRING"));
                v.push_back(Value(c.primary_key ? "yes" : "no"));
                v.push_back(Value(c.not_null ? "yes" : "no"));
                v.push_back(Value(c.references_table));
                v.push_back(Value(c.references_column));
                r.rows.push_back(Row(std::move(v)));
            }
        }
        r.message = "колонок в ER-схеме: " + std::to_string(r.rows.size());
        return r;
    }

public:
    explicit QueryExecutor(Database &db) : db_(db) {}
    Schema schema_for_select(const SelectQuery &q, size_t depth = 0) const
    {
        if (depth >= 16) throw db::QueryError(__func__, "слишком глубокая цепочка VIEW");
        Schema source;
        if (db_.has_view(q.table_name)) {
            if (q.join) throw db::QueryError(__func__, "JOIN поверх VIEW пока не поддерживается");
            SQLParser parser;
            source = schema_for_select(std::get<SelectQuery>(parser.parse(db_.view(q.table_name))), depth + 1);
        } else {
            const Table &left = db_.table(q.table_name);
            if (q.join) {
                const Table &right = db_.table(q.join->right_table);
                if (left.name() == right.name()) throw db::QueryError(__func__, "самосоединение пока не поддерживается");
                for (size_t i=0; i<left.schema().size(); ++i) {
                    auto col=left.schema()[i]; col.name=left.name()+"."+col.name; source.add_column(col);
                }
                for (size_t i=0; i<right.schema().size(); ++i) {
                    auto col=right.schema()[i]; col.name=right.name()+"."+col.name; source.add_column(col);
                }
            } else source = left.schema();
        }
        if (q.all_columns) return source;
        Schema projected;
        for (const auto &name : q.columns) {
            std::string resolved = name;
            if (q.join) resolved = resolve_join_name(name, db_.table(q.table_name), db_.table(q.join->right_table));
            else if (!db_.has_view(q.table_name)) resolved = single_column(db_.table(q.table_name), name);
            projected.add_column(source[source.column_index(resolved)]);
        }
        return projected;
    }
    std::string stream_select(const SelectQuery &q, const std::function<void(const Schema &, const Row &)> &emit)
    {
        if (db_.has_view(q.table_name))
        {
            if (q.join || q.force_index)
                throw db::QueryError(__func__, "JOIN и WITH INDEX поверх VIEW пока не поддерживаются");
            if (view_depth_ >= 16) throw db::QueryError(__func__, "слишком глубокая цепочка VIEW");
            struct Guard { size_t &depth; explicit Guard(size_t &d):depth(d){++depth;} ~Guard(){--depth;} } guard(view_depth_);
            SQLParser parser;
            const auto inner = std::get<SelectQuery>(parser.parse(db_.view(q.table_name)));
            size_t count = 0;
            size_t seen = 0;
            struct LimitReached {};
            if (q.limit && *q.limit == 0) return "строк: 0, источник: VIEW";
            try { stream_select(inner, [&](const Schema &schema, const Row &row) {
                if (q.where)
                    for (const auto &condition : q.where->conditions)
                        if (!matches(row, schema, condition)) return;
                if (seen++ < q.offset) return;
                Schema result_schema;
                DynamicArray<Value> values;
                if (q.all_columns) { result_schema = schema; for (size_t i=0;i<row.size();++i) values.push_back(row[i]); }
                else for (const auto &name : q.columns) {
                    size_t col = schema.column_index(name);
                    result_schema.add_column(schema[col]);
                    values.push_back(row[col]);
                }
                emit(result_schema, Row(std::move(values)));
                ++count;
                if (q.limit && count >= *q.limit) throw LimitReached{};
            }); } catch (const LimitReached &) {}
            return "строк: " + std::to_string(count) + ", источник: VIEW";
        }
        if (q.join)
        {
            const auto result = each_join(q, emit);
            return "строк: " + std::to_string(result.count) + ", метод поиска: " + result.method;
        }
        const Table &t = db_.table(q.table_name);
        Schema result_schema;
        DynamicArray<size_t> cols;
        if (q.all_columns)
        {
            result_schema = t.schema();
            for (size_t i = 0; i < t.schema().size(); ++i)
                cols.push_back(i);
        }
        else
        {
            for (const auto &name : q.columns)
            {
                size_t c = t.schema().column_index(single_column(t, name));
                cols.push_back(c);
                result_schema.add_column(t.schema()[c]);
            }
        }
        if (q.limit && *q.limit == 0)
            return "строк: 0, метод поиска: NO SCAN";
        size_t count = 0;
        size_t seen = 0;
        std::string method;
        candidates(t, q.where, q.force_index, [&](uint64_t, const Row &row)
                   {
            if(q.limit && count>=*q.limit) return false;
            if (seen++ < q.offset) return true;
            DynamicArray<Value> vals;
            for(size_t c:cols) vals.push_back(row[c]);
            emit(result_schema,Row(std::move(vals)));
            ++count;
            return !q.limit || count<*q.limit; }, &method);
        return "строк: " + std::to_string(count) + ", метод поиска: " + method;
    }
    QueryResult execute(const Query &q)
    {
        return std::visit(Overload{[&](const CreateTableQuery &x)
                                   {db_.create_table(x.table_name,x.schema);QueryResult r;r.message="таблица создана";return r; },
                                   [&](const CreateIndexQuery &x)
                                   {auto& t=db_.table(x.table_name);t.create_index(x.index_name,x.column_name,x.unique);QueryResult r;r.message="дисковый B+ индекс создан";return r; },
                                   [&](const DropIndexQuery &x)
                                   {db_.table(x.table_name).drop_index(x.index_name);QueryResult r;r.message="индекс удалён";return r; },
                                   [&](const DropTableQuery &x)
                                   {db_.drop_table(x.table_name);QueryResult r;r.message="таблица удалена";return r; },
                                   [&](const CreateViewQuery &x)
                                   {
                                       SQLParser parser;
                                       auto inner = std::get<SelectQuery>(parser.parse(x.sql));
                                       inner.limit = 0;
                                       stream_select(inner, [](const Schema&,const Row&){});
                                       db_.create_view(x.name,x.sql);
                                       QueryResult r;r.message="представление создано";return r;
                                   },
                                   [&](const DropViewQuery &x)
                                   {db_.drop_view(x.name);QueryResult r;r.message="представление удалено";return r; },
                                   [&](const CreateProcedureQuery &x)
                                   {db_.create_procedure(x.name,x.sql);QueryResult r;r.message="процедура создана";return r; },
                                   [&](const DropProcedureQuery &x)
                                   {db_.drop_procedure(x.name);QueryResult r;r.message="процедура удалена";return r; },
                                   [&](const CallQuery &x)
                                   {SQLParser parser;return execute(parser.parse(db_.procedure(x.name)));},
                                   [&](const InsertQuery &x)
                                   {auto id=db_.table(x.table_name).insert(x.values);QueryResult r;r.affected_rows=1;r.message="вставлена строка, row_id="+std::to_string(id);return r; },
                                   [&](const UpdateQuery &x)
                                   {
                                       auto &t = db_.table(x.table_name);
                                       DynamicArray<std::pair<size_t, Value>> changes;
                                       for (const auto &a : x.assignments)
                                       {
                                           const size_t col = t.schema().column_index(a.column);
                                           t.check_type(col, a.value);
                                           for (const auto &prior : changes)
                                               if (prior.first == col)
                                                   throw db::QueryError(__func__, "колонка повторяется в SET: " + a.column);
                                           changes.push_back({col, a.value});
                                       }
                                       DynamicArray<uint64_t> ids;
                                       // Запоминаем только адреса исходных строк: UPDATE добавляет новые версии в файл.
                                       candidates(t, x.where, {}, [&](uint64_t id, const Row &)
                                                  {ids.push_back(id);return true; });
                                       // Проверяем ограничения до первой записи; сбой самого ввода-вывода всё ещё может дать частичный результат.
                                       if (ids.size() > 1)
                                           for (const auto &index : t.all_indexes())
                                               if (index.unique)
                                                   for (const auto &change : changes)
                                                       if (change.first == index.column)
                                                           throw db::UniqueViolation(__func__, "UPDATE присваивает один ключ нескольким строкам уникального индекса " + index.name);
                                       for (uint64_t id : ids)
                                           t.validate_update(id, changes);
                                       QueryResult r;
                                       for (uint64_t id : ids)
                                       {
                                           t.update(id, changes);
                                           ++r.affected_rows;
                                       }
                                       r.message = "обновлено строк: " + std::to_string(r.affected_rows);
                                       return r;
                                   },
                                   [&](const DeleteQuery &x)
                                   {auto& t=db_.table(x.table_name);QueryResult r;candidates(t,x.where,{},[&](uint64_t id,const Row&){t.remove(id);++r.affected_rows;return true;});r.message="удалено строк: "+std::to_string(r.affected_rows);return r; },
                                   [&](const SelectQuery &x)
                                   { return select(x); },
                                   [&](const ShowTablesQuery &)
                                   { return show_tables(); },
                                   [&](const ShowErQuery &)
                                   { return show_er(); },
                                   [&](const ShowIndexesQuery &x)
                                   { return show_indexes(x); },
                                   [&](const DescribeQuery &x)
                                   { return describe(x); },
                                   [&](const GenerateQuery &x)
                                   {
                                       auto &t = db_.table(x.table_name);
                                       size_t col = t.schema().column_index(x.column_name);
                                       if (t.schema()[col].type != ColumnType::Int)
                                           throw db::TypeMismatch(__func__, "GENERATE требует INT");
                                       DynamicArray<int> seq(x.count);
                                       for (size_t i = 0; i < x.count; ++i)
                                           seq[i] = static_cast<int>(i);
                                       if (x.order == DataOrder::SortedDesc)
                                           std::reverse(seq.begin(), seq.end());
                                       if (x.order == DataOrder::Random)
                                           std::shuffle(seq.begin(), seq.end(), rng_);
                                       for (size_t i = 0; i < x.count; ++i)
                                       {
                                           DynamicArray<Value> v;
                                           for (size_t c = 0; c < t.schema().size(); ++c)
                                           {
                                               if (c == col)
                                                   v.push_back(Value(seq[i]));
                                               else if (t.schema()[c].type == ColumnType::Int)
                                                   v.push_back(Value(static_cast<int>(i)));
                                               else if (t.schema()[c].type == ColumnType::Double)
                                                   v.push_back(Value(static_cast<double>(i)));
                                               else
                                                   v.push_back(Value("row" + std::to_string(i)));
                                           }
                                           t.insert(std::move(v));
                                       }
                                       QueryResult r;
                                       r.affected_rows = x.count;
                                       r.message = "сгенерировано строк: " + std::to_string(x.count);
                                       return r;
                                   },
                                   [&](const BenchmarkQuery &x)
                                   {
                                       SQLParser parser;
                                       Query nested = parser.parse(x.sql);
                                       if (std::holds_alternative<BenchmarkQuery>(nested) || std::holds_alternative<ExitQuery>(nested))
                                           throw db::QueryError(__func__, "эту команду нельзя измерить через BENCHMARK");
                                       const auto start = std::chrono::steady_clock::now();
                                       QueryResult r;
                                       if (const auto *select = std::get_if<SelectQuery>(&nested))
                                       {
                                           // Не сохраняем результат SELECT в памяти и не включаем печать в замер.
                                           r.message = stream_select(*select, [](const Schema &, const Row &) {});
                                       }
                                       else
                                       {
                                           r = execute(nested);
                                       }
                                       const auto finish = std::chrono::steady_clock::now();
                                       const double elapsed_ms = std::chrono::duration<double, std::milli>(finish - start).count();
                                       std::ostringstream time;
                                       time << std::fixed << std::setprecision(6) << elapsed_ms;
                                       if (!r.message.empty()) r.message += ", ";
                                       r.message += "время выполнения: " + time.str() + " мс";
                                       return r;
                                   },
                                   [&](const HelpQuery &)
                                   {QueryResult r;r.message="CREATE TABLE (... column TYPE [NOT NULL] [PRIMARY KEY] [REFERENCES table(column)] ...), CREATE VIEW/PROCEDURE, DROP TABLE/VIEW/PROCEDURE, CREATE [UNIQUE] INDEX, DROP INDEX, CALL, INSERT ... VALUES (..., NULL, ...), UPDATE, DELETE, SELECT ... [INNER|LEFT|RIGHT|FULL JOIN ... ON ...] [WHERE column IS [NOT] NULL] [LIMIT ...], BENCHMARK <команда>, SHOW TABLES, SHOW INDEXES, SHOW ER, DESCRIBE, GENERATE, EXIT.";return r; },
                                   [&](const ExitQuery &)
                                   {QueryResult r;r.stop=true;r.message="завершение работы";return r; }},
                          q);
    }
};
