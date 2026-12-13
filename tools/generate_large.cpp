#include <cstdint>
#include <climits>
#include <filesystem>
#include <iostream>
#include <string>
#include "core/Database.h"

// Создаёт демонстрационную таблицу около 1 ГБ без хранения строк в памяти.
int main(int argc, char **argv)
{
    const std::string directory = argc > 1 ? argv[1] : "benchmark_db";
    constexpr size_t payload_size = 3000;
    try
    {
        const uint64_t rows = argc > 2 ? std::stoull(argv[2]) : 210000;
        if (rows == 0 || rows > INT_MAX)
            throw db::SchemaViolation(__func__, "число строк должно быть в диапазоне 1..INT_MAX");
        Database db(directory);
        if (db.has_table("big_rows"))
        {
            std::cerr << "Таблица big_rows уже существует в " << directory << "\n";
            return 1;
        }
        Schema schema;
        schema.add_column({"id", ColumnType::Int, false});
        schema.add_column({"probe", ColumnType::Int, false});
        schema.add_column({"payload", ColumnType::String, false});
        db.create_table("big_rows", std::move(schema));
        Table &table = db.table("big_rows");
        table.create_index("idx_big_id", "id", false);

        const std::string payload(payload_size, 'x');
        for (uint64_t i = 0; i < rows; ++i)
        {
            DynamicArray<Value> values;
            values.push_back(Value(static_cast<int>(i)));
            values.push_back(Value(static_cast<int>(i)));
            values.push_back(Value(payload));
            table.insert_bulk(std::move(values));
            if ((i + 1) % 1000 == 0) table.flush();
            if ((i + 1) % 10000 == 0)
                std::cerr << "Записано строк: " << (i + 1) << "/" << rows << "\n";
        }
        table.flush();
        const auto bytes = std::filesystem::file_size(directory + "/big_rows.pages");
        std::cout << "Готово: " << rows << " строк, " << bytes << " байт ("
                  << double(bytes) / (1024 * 1024 * 1024) << " ГиБ)\n";
        std::cout << "Индексированный столбец: id; столбец без индекса: probe.\n";
    }
    catch (const std::exception &e)
    {
        std::cerr << "Ошибка: " << e.what() << "\n";
        return 1;
    }
}
