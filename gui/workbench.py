#!/usr/bin/env python3
"""Графический клиент учебной СУБД. Требуется стандартный модуль tkinter."""

import argparse
import csv
import queue
import threading
import tkinter as tk
from pathlib import Path
from tkinter import filedialog, messagebox, scrolledtext, ttk

from client import ProtocolClient, split_sql
from highlight import spans


ROOT = Path(__file__).resolve().parents[1]
EXECUTABLE = ROOT / 'bin' / 'db_cli'
PAGE_SIZE = 100


class Worker:
    """Весь обмен с db_cli выполняется в одном фоновом потоке."""

    def __init__(self, data_dir: Path):
        self.jobs: queue.Queue = queue.Queue()
        self.events: queue.Queue = queue.Queue()
        self.thread = threading.Thread(target=self._run, args=(data_dir,), daemon=True)
        self.thread.start()

    def _run(self, data_dir: Path) -> None:
        client = None
        try:
            client = ProtocolClient(EXECUTABLE, data_dir)
            while True:
                job = self.jobs.get()
                if job is None:
                    break
                kind, commands, page = job
                failed = False
                for sql in commands:
                    try:
                        response = client.request(sql, PAGE_SIZE, page * PAGE_SIZE,
                                                  include_total=kind not in ('page', 'refresh', 'er'))
                    except Exception as exc:
                        response = {'ok': False, 'error': str(exc)}
                    self.events.put(('result', kind, sql, page, response))
                    if not response.get('ok'):
                        failed = True
                        break
                self.events.put(('done', kind, failed))
        finally:
            if client:
                client.close()

    def stop(self) -> None:
        self.jobs.put(None)


class Workbench(tk.Tk):
    def __init__(self, data_dir: Path):
        super().__init__()
        self.title('PageLeafDB — Workbench')
        self.geometry('1180x760')
        self.minsize(850, 530)
        self.data_dir = data_dir
        self.file_path: Path | None = None
        self.worker = Worker(data_dir)
        self.busy = False
        self.last_columns: list[str] = []
        self.last_rows: list[list] = []
        self.page_query: str | None = None
        self.page_index = 0
        self.has_more = False
        self.total_rows = 0
        self.total_pages = 0
        self.highlight_job = None
        self._build_ui()
        self.protocol('WM_DELETE_WINDOW', self._close)
        self.after(50, self._poll)
        self.after(100, self.refresh_tables)

    def _build_ui(self) -> None:
        toolbar = ttk.Frame(self, padding=6)
        toolbar.pack(fill='x')
        buttons = [
            ('Открыть SQL', self.open_sql), ('Сохранить SQL', self.save_sql),
            ('Выполнить выделение', self.run_selected), ('Выполнить скрипт', self.run_script),
            ('Обновить таблицы', self.refresh_tables), ('Каталог базы', self.change_directory),
            ('ER-диаграмма', self.show_er_diagram), ('Экспорт CSV', self.export_csv),
        ]
        self.action_buttons = []
        for label, action in buttons:
            button = ttk.Button(toolbar, text=label, command=action)
            button.pack(side='left', padx=2)
            self.action_buttons.append(button)

        content = ttk.PanedWindow(self, orient='horizontal')
        content.pack(fill='both', expand=True, padx=6, pady=(0, 6))
        sidebar = ttk.Frame(content, padding=4)
        content.add(sidebar, weight=1)
        ttk.Label(sidebar, text='Таблицы').pack(anchor='w')
        self.tables = ttk.Treeview(sidebar, columns=('rows', 'indexes'), show='tree headings', selectmode='browse')
        self.tables.heading('#0', text='Имя')
        self.tables.heading('rows', text='Строк')
        self.tables.heading('indexes', text='Индексов')
        self.tables.column('#0', width=145, stretch=True)
        self.tables.column('rows', width=58, stretch=False, anchor='e')
        self.tables.column('indexes', width=76, stretch=False, anchor='e')
        self.tables.pack(fill='both', expand=True)
        self.tables.bind('<Double-1>', lambda _event: self.preview_table())
        sidebar_actions = ttk.Frame(sidebar)
        sidebar_actions.pack(fill='x', pady=(5, 0))
        ttk.Button(sidebar_actions, text='Показать строки', command=self.preview_table).pack(side='left')
        ttk.Button(sidebar_actions, text='Структура', command=self.describe_table).pack(side='left', padx=4)

        right = ttk.PanedWindow(content, orient='vertical')
        content.add(right, weight=4)
        editor_frame = ttk.Frame(right, padding=4)
        right.add(editor_frame, weight=2)
        ttk.Label(editor_frame, text='SQL-скрипт').pack(anchor='w')
        self.editor = scrolledtext.ScrolledText(editor_frame, wrap='none', undo=True, font=('DejaVu Sans Mono', 11))
        self.editor.pack(fill='both', expand=True)
        self.editor.insert('1.0', '-- Введите SQL или откройте файл .sql\n-- Например: SHOW TABLES;\n')
        self.editor.tag_configure('keyword', foreground='#2154ad', font=('DejaVu Sans Mono', 11, 'bold'))
        self.editor.tag_configure('string', foreground='#a34700')
        self.editor.tag_configure('number', foreground='#8b2cb1')
        self.editor.tag_configure('comment', foreground='#65806b')
        self.editor.bind('<<Modified>>', self._editor_modified)
        self.editor.edit_modified(False)
        self._highlight()

        output_frame = ttk.Frame(right, padding=4)
        right.add(output_frame, weight=2)
        notebook = ttk.Notebook(output_frame)
        notebook.pack(fill='both', expand=True)
        result_frame = ttk.Frame(notebook)
        log_frame = ttk.Frame(notebook)
        notebook.add(result_frame, text='Результат')
        notebook.add(log_frame, text='Журнал')
        page_bar = ttk.Frame(result_frame)
        page_bar.grid(row=0, column=0, columnspan=2, sticky='ew', pady=(0, 4))
        self.prev_button = ttk.Button(page_bar, text='← Назад', command=self.previous_page, state='disabled')
        self.prev_button.pack(side='left')
        self.page_label = tk.StringVar(value='Страница 1')
        ttk.Label(page_bar, textvariable=self.page_label, padding=(8, 0)).pack(side='left')
        self.next_button = ttk.Button(page_bar, text='Далее →', command=self.next_page, state='disabled')
        self.next_button.pack(side='left')
        ttk.Label(page_bar, text='Перейти к странице:').pack(side='left', padx=(14, 4))
        self.page_number = tk.StringVar(value='1')
        self.page_entry = ttk.Entry(page_bar, width=8, textvariable=self.page_number, state='disabled')
        self.page_entry.pack(side='left')
        self.page_entry.bind('<Return>', lambda _event: self.goto_page())
        self.goto_button = ttk.Button(page_bar, text='Перейти', command=self.goto_page, state='disabled')
        self.goto_button.pack(side='left', padx=4)
        self.result = ttk.Treeview(result_frame, show='headings')
        sy = ttk.Scrollbar(result_frame, orient='vertical', command=self.result.yview)
        sx = ttk.Scrollbar(result_frame, orient='horizontal', command=self.result.xview)
        self.result.configure(yscrollcommand=sy.set, xscrollcommand=sx.set)
        result_frame.grid_rowconfigure(1, weight=1)
        result_frame.grid_columnconfigure(0, weight=1)
        self.result.grid(row=1, column=0, sticky='nsew')
        sy.grid(row=1, column=1, sticky='ns')
        sx.grid(row=2, column=0, sticky='ew')
        self.log = scrolledtext.ScrolledText(log_frame, state='disabled', wrap='word', font=('DejaVu Sans Mono', 10))
        self.log.pack(fill='both', expand=True)
        self.status = tk.StringVar(value=f'Каталог базы: {self.data_dir}')
        ttk.Label(self, textvariable=self.status, relief='sunken', anchor='w', padding=4).pack(fill='x')

        self.bind('<Control-o>', lambda _event: self.open_sql())
        self.bind('<Control-s>', lambda _event: self.save_sql())
        self.bind('<Control-Return>', lambda _event: self.run_selected())
        self.bind('<F5>', lambda _event: self.run_script())

    def _set_busy(self, busy: bool) -> None:
        self.busy = busy
        for button in self.action_buttons:
            button.configure(state='disabled' if busy else 'normal')

    def _submit(self, kind: str, commands: list[str], page: int = 0) -> None:
        if self.busy or not commands:
            return
        self._set_busy(True)
        self.status.set(f'Выполняется: {len(commands)} команд(ы)')
        self.worker.jobs.put((kind, commands, page))

    def _poll(self) -> None:
        try:
            while True:
                event = self.worker.events.get_nowait()
                if event[0] == 'result':
                    _, kind, sql, page, response = event
                    if kind == 'refresh':
                        if response.get('ok'):
                            self._show_tables(response.get('rows', []))
                        else:
                            self._append_log('Ошибка обновления таблиц: ' + response.get('error', ''))
                    elif kind == 'er':
                        if response.get('ok'):
                            self._draw_er(response.get('rows', []))
                        else:
                            self._append_log('Ошибка ER-диаграммы: ' + response.get('error', ''))
                    else:
                        self._append_log(sql.strip() + '\n' + (
                            response.get('message', '') if response.get('ok')
                            else 'Ошибка: ' + response.get('error', '')))
                        if response.get('ok') and response.get('columns'):
                            self._show_result(response['columns'], response.get('rows', []))
                        if response.get('ok'):
                            self.page_query = sql if response.get('pageable') else None
                            self.page_index = page if self.page_query else 0
                            self.has_more = bool(response.get('has_more'))
                            if self.page_query and kind != 'page':
                                self.total_rows = int(response.get('total_rows', len(response.get('rows', []))))
                                self.total_pages = (self.total_rows + PAGE_SIZE - 1) // PAGE_SIZE
                            elif not self.page_query:
                                self.total_rows = self.total_pages = 0
                            self._update_pagination()
                elif event[0] == 'done':
                    _, kind, failed = event
                    self._set_busy(False)
                    self.status.set(('Ошибка выполнения' if failed else 'Готово') + f' — {self.data_dir}')
                    if kind == 'script':
                        self.after(10, self.refresh_tables)
        except queue.Empty:
            pass
        self.after(50, self._poll)

    def _append_log(self, text: str) -> None:
        self.log.configure(state='normal')
        self.log.insert('end', text + '\n\n')
        self.log.see('end')
        self.log.configure(state='disabled')

    def _show_result(self, columns: list[str], rows: list[list]) -> None:
        self.last_columns, self.last_rows = columns, rows
        self.result.delete(*self.result.get_children())
        ids = [f'c{i}' for i in range(len(columns))]
        self.result.configure(columns=ids)
        for identifier, name in zip(ids, columns):
            self.result.heading(identifier, text=name)
            self.result.column(identifier, width=max(110, min(320, len(name) * 12 + 30)), stretch=True)
        for row in rows:
            self.result.insert('', 'end', values=[self._display(value) for value in row])

    def _update_pagination(self) -> None:
        self.page_label.set(
            f'Страница {self.page_index + 1} из {self.total_pages} · всего строк: {self.total_rows}'
            if self.page_query and self.total_pages else
            'Страниц: 0 · всего строк: 0' if self.page_query else 'Результат')
        self.page_number.set(str(self.page_index + 1))
        self.prev_button.configure(state='normal' if self.page_query and self.page_index > 0 else 'disabled')
        self.next_button.configure(state='normal' if self.page_query and self.has_more else 'disabled')
        state = 'normal' if self.page_query and self.total_pages else 'disabled'
        self.page_entry.configure(state=state)
        self.goto_button.configure(state=state)

    def previous_page(self) -> None:
        if self.page_query and self.page_index > 0:
            self._submit('page', [self.page_query], self.page_index - 1)

    def next_page(self) -> None:
        if self.page_query and self.has_more:
            self._submit('page', [self.page_query], self.page_index + 1)

    def goto_page(self) -> None:
        if not self.page_query or self.busy:
            return
        try:
            number = int(self.page_number.get())
        except ValueError:
            messagebox.showerror('Страница', 'Введите целый номер страницы.')
            return
        if number < 1 or number > self.total_pages:
            messagebox.showerror('Страница', f'Номер должен быть от 1 до {self.total_pages}.')
            return
        if number != self.page_index + 1:
            self._submit('page', [self.page_query], number - 1)

    def _editor_modified(self, _event=None) -> None:
        if not self.editor.edit_modified():
            return
        self.editor.edit_modified(False)
        if self.highlight_job is not None:
            self.after_cancel(self.highlight_job)
        self.highlight_job = self.after(180, self._highlight)

    def _highlight(self) -> None:
        self.highlight_job = None
        for kind in ('keyword', 'string', 'number', 'comment'):
            self.editor.tag_remove(kind, '1.0', 'end')
        sql = self.editor.get('1.0', 'end-1c')
        for kind, start, end in spans(sql):
            self.editor.tag_add(kind, f'1.0+{start}c', f'1.0+{end}c')

    @staticmethod
    def _display(value) -> str:
        return 'NULL' if value is None else str(value)

    def _show_tables(self, rows: list[list]) -> None:
        self.tables.delete(*self.tables.get_children())
        for row in rows:
            if len(row) >= 3:
                self.tables.insert('', 'end', text=str(row[0]), values=(row[1], row[2]))

    def _selected_table(self) -> str | None:
        selection = self.tables.selection()
        if not selection:
            messagebox.showinfo('Таблицы', 'Выберите таблицу слева.')
            return None
        return self.tables.item(selection[0], 'text')

    def preview_table(self) -> None:
        name = self._selected_table()
        if name:
            self._submit('query', [f'SELECT * FROM {name};'])

    def describe_table(self) -> None:
        name = self._selected_table()
        if name:
            self._submit('query', [f'DESCRIBE {name};'])

    def refresh_tables(self) -> None:
        self._submit('refresh', ['SHOW TABLES;'])

    def show_er_diagram(self) -> None:
        self._submit('er', ['SHOW ER;'])

    def _draw_er(self, rows: list[list]) -> None:
        """Строит передвижные таблицы и связи FK → PK в прокручиваемом окне."""
        window = tk.Toplevel(self)
        window.title('ER-диаграмма')
        window.geometry('960x650')
        ttk.Label(window, text='Перетаскивайте таблицы мышью, чтобы расположить их удобнее.',
                  padding=(8, 5)).pack(anchor='w')
        frame = ttk.Frame(window)
        frame.pack(fill='both', expand=True)
        canvas = tk.Canvas(frame, background='#f6f8fb')
        sy = ttk.Scrollbar(frame, orient='vertical', command=canvas.yview)
        sx = ttk.Scrollbar(frame, orient='horizontal', command=canvas.xview)
        canvas.configure(yscrollcommand=sy.set, xscrollcommand=sx.set)
        frame.rowconfigure(0, weight=1)
        frame.columnconfigure(0, weight=1)
        canvas.grid(row=0, column=0, sticky='nsew')
        sy.grid(row=0, column=1, sticky='ns')
        sx.grid(row=1, column=0, sticky='ew')
        tables: dict[str, list[list]] = {}
        for row in rows:
            tables.setdefault(str(row[0]), []).append(row)
        if not tables:
            canvas.create_text(40, 35, text='Таблиц пока нет', anchor='w')
            return
        positions: dict[str, tuple[float, float, float]] = {}
        table_tags: dict[str, str] = {}
        box_width, row_height = 260, 25
        for index, (name, columns) in enumerate(tables.items()):
            x = 40 + (index % 3) * 340
            y = 40 + (index // 3) * 300
            height = 37 + len(columns) * row_height
            positions[name] = (x, y, height)
            tag = f'table_{index}'
            table_tags[tag] = name
            canvas.create_rectangle(x, y, x + box_width, y + height, fill='white',
                                    outline='#55708d', width=2, tags=(tag,))
            canvas.create_rectangle(x, y, x + box_width, y + 34, fill='#dce8f5',
                                    outline='#55708d', tags=(tag,))
            canvas.create_text(x + 10, y + 17, text=name, anchor='w',
                               font=('DejaVu Sans', 11, 'bold'), tags=(tag,))
            for col_index, column in enumerate(columns):
                marker = 'PK' if column[3] == 'yes' else 'FK' if column[5] else '  '
                label = f'{marker}  {column[1]} : {column[2]}'
                if column[4] != 'yes':
                    label += '  NULL'
                canvas.create_text(x + 10, y + 49 + col_index * row_height,
                                   text=label, anchor='w', font=('DejaVu Sans Mono', 9), tags=(tag,))
        relations = []

        def relation_coords(child: str, child_index: int, parent: str, parent_index: int) -> tuple[float, ...]:
            x, y, _ = positions[child]
            px, py, _ = positions[parent]
            start_y = y + 49 + child_index * row_height
            end_y = py + 49 + parent_index * row_height
            start_x = x + box_width
            end_x = px
            bend_x = start_x + 25 if start_x <= end_x else max(start_x, end_x) + 35
            return start_x, start_y, bend_x, start_y, bend_x, end_y, end_x, end_y

        for name, columns in tables.items():
            for col_index, column in enumerate(columns):
                parent = str(column[5])
                if parent not in positions:
                    continue
                parent_index = next((i for i, c in enumerate(tables[parent]) if c[1] == column[6]), 0)
                line = canvas.create_line(*relation_coords(name, col_index, parent, parent_index),
                                          fill='#a34700', width=2, arrow='last', tags='relation')
                relations.append((line, name, col_index, parent, parent_index))
        canvas.tag_lower('relation')

        def update_scrollregion() -> None:
            bounds = canvas.bbox('all')
            if bounds:
                canvas.configure(scrollregion=(min(0, bounds[0] - 25), min(0, bounds[1] - 25),
                                               bounds[2] + 25, bounds[3] + 25))

        drag: dict[str, object] = {}

        def start_drag(event: tk.Event) -> None:
            current = canvas.find_withtag('current')
            if not current:
                return
            tag = next((item for item in canvas.gettags(current[0]) if item in table_tags), None)
            if tag is None:
                return
            drag.update(tag=tag, name=table_tags[tag], x=canvas.canvasx(event.x), y=canvas.canvasy(event.y))
            canvas.tag_raise(tag)
            canvas.configure(cursor='fleur')

        def move_drag(event: tk.Event) -> None:
            if not drag:
                return
            x, y = canvas.canvasx(event.x), canvas.canvasy(event.y)
            name = drag['name']
            old_x, old_y, height = positions[name]
            dx, dy = max(10 - old_x, x - drag['x']), max(10 - old_y, y - drag['y'])
            if dx == 0 and dy == 0:
                return
            canvas.move(drag['tag'], dx, dy)
            positions[name] = (old_x + dx, old_y + dy, height)
            drag['x'], drag['y'] = x, y
            for line, child, child_index, parent, parent_index in relations:
                if name == child or name == parent:
                    canvas.coords(line, *relation_coords(child, child_index, parent, parent_index))
            update_scrollregion()

        def stop_drag(_event: tk.Event) -> None:
            drag.clear()
            canvas.configure(cursor='')

        canvas.bind('<ButtonPress-1>', start_drag)
        canvas.bind('<B1-Motion>', move_drag)
        canvas.bind('<ButtonRelease-1>', stop_drag)
        update_scrollregion()

    def run_selected(self) -> None:
        try:
            text = self.editor.get('sel.first', 'sel.last')
        except tk.TclError:
            text = self.editor.get('insert linestart', 'insert lineend')
        self._run_text(text, 'query')

    def run_script(self) -> None:
        self._run_text(self.editor.get('1.0', 'end'), 'script')

    def _run_text(self, text: str, kind: str) -> None:
        try:
            commands = split_sql(text)
        except ValueError as exc:
            messagebox.showerror('SQL-скрипт', str(exc))
            return
        for i, command in enumerate(commands):
            if command.rstrip(' ;\t\r\n').upper() in ('EXIT', 'QUIT'):
                commands = commands[:i]
                self._append_log('EXIT/QUIT завершает консольный скрипт; в графическом клиенте выполнение остановлено перед этой командой.')
                break
        if not commands:
            self.status.set('Нет команд для выполнения')
            return
        self._submit(kind, commands)

    def open_sql(self) -> None:
        path = filedialog.askopenfilename(filetypes=[('SQL-скрипты', '*.sql'), ('Все файлы', '*')])
        if not path:
            return
        try:
            content = Path(path).read_text(encoding='utf-8-sig')
        except OSError as exc:
            messagebox.showerror('Открыть SQL', str(exc))
            return
        self.editor.delete('1.0', 'end')
        self.editor.insert('1.0', content)
        self.file_path = Path(path)
        self.title(f'{self.file_path.name} — PageLeafDB Workbench')

    def save_sql(self) -> None:
        path = self.file_path
        if path is None:
            name = filedialog.asksaveasfilename(defaultextension='.sql', filetypes=[('SQL-скрипты', '*.sql')])
            if not name:
                return
            path = Path(name)
        try:
            path.write_text(self.editor.get('1.0', 'end-1c'), encoding='utf-8')
        except OSError as exc:
            messagebox.showerror('Сохранить SQL', str(exc))
            return
        self.file_path = path
        self.title(f'{path.name} — PageLeafDB Workbench')
        self.status.set(f'Сохранено: {path}')

    def export_csv(self) -> None:
        if not self.last_columns:
            messagebox.showinfo('Экспорт CSV', 'Сначала выполните запрос с результатом.')
            return
        name = filedialog.asksaveasfilename(defaultextension='.csv', filetypes=[('CSV', '*.csv')])
        if not name:
            return
        try:
            with open(name, 'w', newline='', encoding='utf-8-sig') as file:
                writer = csv.writer(file)
                writer.writerow(self.last_columns)
                writer.writerows(self.last_rows)
        except OSError as exc:
            messagebox.showerror('Экспорт CSV', str(exc))
            return
        self.status.set(f'Экспортировано: {name}')

    def change_directory(self) -> None:
        if self.busy:
            return
        name = filedialog.askdirectory(initialdir=self.data_dir)
        if not name:
            return
        self.worker.stop()
        self.data_dir = Path(name)
        self.worker = Worker(self.data_dir)
        self.last_columns, self.last_rows = [], []
        self.page_query, self.page_index, self.has_more = None, 0, False
        self.total_rows = self.total_pages = 0
        self._update_pagination()
        self._show_result([], [])
        self.refresh_tables()

    def _close(self) -> None:
        self.worker.stop()
        self.destroy()


def main() -> None:
    args = argparse.ArgumentParser(description='Графический клиент PageLeafDB')
    args.add_argument('--data-dir', type=Path, default=ROOT / 'database')
    options = args.parse_args()
    if not EXECUTABLE.is_file():
        raise SystemExit('Сначала соберите СУБД: ./c.sh')
    Workbench(options.data_dir.resolve()).mainloop()


if __name__ == '__main__':
    main()
