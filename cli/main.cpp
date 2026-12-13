#include <algorithm>
#include <iomanip>
#include <iostream>
#include <limits>
#include <sstream>
#include <string>
#include <variant>

#include "../core/Database.h"
#include "../core/DbExceptions.h"
#include "../core/Query.h"
#include "../core/QueryExecutor.h"
#include "../core/SQLParser.h"


// Вывод результата запроса

// Таблица для SELECT / SHOW / DESCRIBE
static void print_result_table(const QueryResult& r) {
    const size_t ncols = r.schema.size();
    if (ncols == 0 || r.rows.size() == 0) return;

    DynamicArray<std::string> headers(ncols);
    DynamicArray<size_t> widths(ncols, 0);
    for (size_t c = 0; c < ncols; ++c) {
        headers[c] = r.schema[c].name;
        widths[c] = headers[c].size();
    }

    DynamicArray<DynamicArray<std::string>> cells(r.rows.size());
    for (size_t i = 0; i < r.rows.size(); ++i) {
        cells[i].resize(ncols);
        for (size_t c = 0; c < ncols; ++c) {
            cells[i][c] = r.rows[i][c].to_string();
            widths[c] = std::max(widths[c], cells[i][c].size());
        }
    }

    auto separator = [&]() {
        std::cout << "+";
        for (size_t c = 0; c < ncols; ++c) {
            std::cout << std::string(widths[c] + 2, '-') << "+";
        }
        std::cout << "\n";
    };

    separator();
    std::cout << "|";
    for (size_t c = 0; c < ncols; ++c) {
        std::cout << " " << std::left << std::setw(static_cast<int>(widths[c]))
                  << headers[c] << " |";
    }
    std::cout << "\n";
    separator();

    for (size_t i = 0; i < cells.size(); ++i) {
        std::cout << "|";
        for (size_t c = 0; c < ncols; ++c) {
            std::cout << " " << std::left << std::setw(static_cast<int>(widths[c]))
                      << cells[i][c] << " |";
        }
        std::cout << "\n";
    }
    separator();
}

static void print_result(const QueryResult& r) {
    if (r.schema.size() > 0 && r.rows.size() > 0) {
        print_result_table(r);
    }
    if (!r.message.empty()) {
        std::cout << r.message << "\n";
    }
}

// Приветствие и интерактивный цикл команд
static void print_banner() {
    std::cout << "======================================================\n";
    std::cout << "  PageLeafDB — СУБД с дисковым B+ деревом\n";
    std::cout << "  Введите HELP для списка команд, EXIT для выхода.\n";
    std::cout << "======================================================\n";
}

// Простой построчный JSON-ответ для графического клиента.
static void json_string(std::ostream& out, const std::string& value) {
    static const char* hex = "0123456789abcdef";
    out << '"';
    for (unsigned char ch : value) {
        if (ch == '"' || ch == '\\') { out << '\\' << static_cast<char>(ch); }
        else if (ch == '\n') out << "\\n";
        else if (ch == '\r') out << "\\r";
        else if (ch == '\t') out << "\\t";
        else if (ch < 0x20) { out << "\\u00" << hex[ch >> 4] << hex[ch & 15]; }
        else out << static_cast<char>(ch);
    }
    out << '"';
}

static void json_value(std::ostream& out, const Value& value) {
    if (value.is_null()) out << "null";
    else if (value.is_string()) json_string(out, std::get<std::string>(value.data));
    else if (value.is_int()) out << std::get<int>(value.data);
    else out << std::setprecision(std::numeric_limits<double>::max_digits10)
             << std::get<double>(value.data);
}

static void json_result(std::ostream& out, const QueryResult& result,
                        size_t visible, bool has_more, bool pageable, std::optional<size_t> total_rows) {
    out << "{\"ok\":true,\"message\":";
    json_string(out, result.message);
    out << ",\"columns\":[";
    for (size_t i = 0; i < result.schema.size(); ++i) {
        if (i) out << ',';
        json_string(out, result.schema[i].name);
    }
    out << "],\"rows\":[";
    const size_t count = has_more ? visible : result.rows.size();
    for (size_t i = 0; i < count; ++i) {
        if (i) out << ',';
        out << '[';
        for (size_t j = 0; j < result.rows[i].size(); ++j) {
            if (j) out << ',';
            json_value(out, result.rows[i][j]);
        }
        out << ']';
    }
    out << "],\"truncated\":" << (has_more ? "true" : "false")
        << ",\"has_more\":" << (has_more ? "true" : "false")
        << ",\"pageable\":" << (pageable ? "true" : "false");
    if (total_rows) out << ",\"total_rows\":" << *total_rows;
    out << '}';
}

// Запрос: длина SQL в байтах [размер страницы смещение подсчёт], перевод строки, байты SQL.
// Ответ: один JSON-объект на строку. Размер страницы ограничен 500 строками.
static int run_protocol(Database& db, SQLParser& parser, QueryExecutor& executor) {
    std::string header;
    while (std::getline(std::cin, header)) {
        try {
            std::istringstream input(header);
            size_t length = 0, visible = 500, page_offset = 0, count_flag = 0;
            std::string extra;
            if (!(input >> length) || length > 1024 * 1024)
                throw db::QueryError(__func__, "неверная длина команды");
            if (input >> visible) {
                if (!(input >> page_offset) || visible == 0 || visible > 500)
                    throw db::QueryError(__func__, "неверные параметры страницы");
                if (input >> count_flag) {
                    if (count_flag > 1 || (input >> extra))
                        throw db::QueryError(__func__, "неверный параметр подсчёта");
                } else if (!input.eof()) throw db::QueryError(__func__, "неверный заголовок команды");
            } else if (!input.eof()) throw db::QueryError(__func__, "неверный заголовок команды");
            std::string sql(length, '\0');
            if (!std::cin.read(sql.data(), static_cast<std::streamsize>(length)))
                throw db::StorageError(__func__, "неполная команда клиента");
            Query q = parser.parse(sql);
            if (const auto* call = std::get_if<CallQuery>(&q)) {
                Query stored = parser.parse(db.procedure(call->name));
                if (std::holds_alternative<SelectQuery>(stored)) q = std::move(stored);
            }
            QueryResult result;
            bool has_more = false, pageable = false;
            std::optional<size_t> total_rows;
            if (auto* select = std::get_if<SelectQuery>(&q)) {
                pageable = true;
                if (count_flag) {
                    if (!select->where && !select->join && !db.has_view(select->table_name)) {
                        size_t count = db.table(select->table_name).alive_count();
                        count = count > select->offset ? count - select->offset : 0;
                        total_rows = select->limit ? std::min(count, *select->limit) : count;
                    } else {
                        size_t count = 0;
                        executor.stream_select(*select, [&](const Schema&, const Row&) { ++count; });
                        total_rows = count;
                    }
                }
                SelectQuery limited = *select;
                if (page_offset > std::numeric_limits<size_t>::max() - limited.offset)
                    throw db::QueryError(__func__, "слишком большое смещение страницы");
                limited.offset += page_offset;
                const size_t remaining = select->limit && page_offset < *select->limit
                    ? *select->limit - page_offset : (select->limit ? 0 : visible + 1);
                limited.limit = std::min(remaining, visible + 1);
                result.schema = executor.schema_for_select(limited);
                result.message = executor.stream_select(limited, [&](const Schema& schema, const Row& row) {
                    result.schema = schema;
                    result.rows.push_back(row);
                });
                has_more = result.rows.size() > visible;
                if (has_more) result.message = "Показаны строки " + std::to_string(page_offset + 1) + "–" + std::to_string(page_offset + visible) + "; доступны следующие";
            } else result = executor.execute(q);
            json_result(std::cout, result, visible, has_more, pageable, total_rows);
            std::cout << '\n' << std::flush;
            if (result.stop) break;
        } catch (const std::exception& e) {
            std::cout << "{\"ok\":false,\"error\":";
            json_string(std::cout, e.what());
            std::cout << "}\n" << std::flush;
        }
    }
    return 0;
}

int main(int argc, char **argv) {
    std::string data_dir = "database";
    bool protocol = false;
    for (int i = 1; i < argc; ++i) {
        if (std::string(argv[i]) == "--data-dir" && i + 1 < argc) data_dir = argv[++i];
        else if (std::string(argv[i]) == "--protocol") protocol = true;
        else {
            std::cerr << "Использование: db_cli [--data-dir КАТАЛОГ] [--protocol]\n";
            return 1;
        }
    }
    if (!protocol) print_banner();

    Database    db(data_dir);
    SQLParser   parser;
    QueryExecutor executor(db);

    if (protocol) return run_protocol(db, parser, executor);

    std::string line;
    std::cout << "sql> " << std::flush;
    while (std::getline(std::cin, line)) {
        // Пропустить пустые строки и комментарии
        const size_t first = line.find_first_not_of(" \t\r\n");
        if (first == std::string::npos) {
            std::cout << "sql> " << std::flush;
            continue;
        }
        if (line.compare(first, 2, "--") == 0) {
            std::cout << "sql> " << std::flush;
            continue;
        }

        try {
            Query q = parser.parse(line);
            // SELECT внутри процедуры также выводим потоком, без накопления результата.
            if (const auto *call = std::get_if<CallQuery>(&q)) {
                Query stored = parser.parse(db.procedure(call->name));
                if (std::holds_alternative<SelectQuery>(stored)) q = std::move(stored);
            }
            if (std::holds_alternative<SelectQuery>(q)) {
                // Выводим строки сразу, не накапливая весь результат в оперативной памяти.
                const std::string message = executor.stream_select(
                    std::get<SelectQuery>(q),
                    [](const Schema& schema, const Row& row) {
                        for (size_t i = 0; i < schema.size(); ++i) {
                            if (i) std::cout << " | ";
                            std::cout << schema[i].name << "=" << row[i].to_string();
                        }
                        std::cout << "\n";
                    });
                std::cout << message << "\n";
                std::cout << "sql> " << std::flush;
                continue;
            }
            QueryResult r = executor.execute(q);
            print_result(r);

            if (r.stop) break;
        } catch (const std::exception& e) {
            std::cout << "Ошибка: " << e.what() << "\n";
        }

        std::cout << "sql> " << std::flush;
    }

    std::cout << "\nРабота завершена.\n";
    return 0;
}
