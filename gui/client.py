"""Тонкий клиент для машинного режима db_cli."""

import json
import subprocess
from pathlib import Path


def split_sql(script: str) -> list[str]:
    """Разделяет SQL по ; вне строк и комментариев --."""
    commands: list[str] = []
    current: list[str] = []
    quoted = False
    comment = False
    i = 0
    while i < len(script):
        ch = script[i]
        nxt = script[i + 1] if i + 1 < len(script) else ''
        if comment:
            if ch == '\n':
                comment = False
                current.append(' ')
            i += 1
            continue
        if ch == "'":
            current.append(ch)
            if quoted and nxt == "'":
                current.append(nxt)
                i += 2
                continue
            quoted = not quoted
        elif not quoted and ch == '-' and nxt == '-':
            comment = True
            i += 2
            continue
        elif not quoted and ch == ';':
            command = ''.join(current).strip()
            if command:
                commands.append(command + ';')
            current.clear()
        else:
            current.append(ch)
        i += 1
    if quoted:
        raise ValueError('Незакрытая строка в SQL-скрипте')
    command = ''.join(current).strip()
    if command:
        commands.append(command)
    return commands


class ProtocolClient:
    """Держит один процесс СУБД; каждый request возвращает один JSON-ответ."""

    def __init__(self, executable: Path, data_dir: Path):
        self.process = subprocess.Popen(
            [str(executable), '--protocol', '--data-dir', str(data_dir)],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
        )

    def request(self, sql: str, page_size: int = 500, offset: int = 0,
                include_total: bool = False) -> dict:
        encoded = sql.encode('utf-8')
        if len(encoded) > 1024 * 1024:
            raise ValueError('Команда длиннее 1 МиБ')
        if not 1 <= page_size <= 500 or offset < 0:
            raise ValueError('Неверные параметры страницы')
        assert self.process.stdin is not None
        assert self.process.stdout is not None
        header = f'{len(encoded)} {page_size} {offset} {int(include_total)}\n'.encode('ascii')
        self.process.stdin.write(header + encoded)
        self.process.stdin.flush()
        line = self.process.stdout.readline()
        if not line:
            details = ''
            if self.process.poll() is not None and self.process.stderr is not None:
                details = self.process.stderr.read().decode('utf-8', errors='replace').strip()
            raise RuntimeError('СУБД завершила работу' + (': ' + details if details else ''))
        return json.loads(line)

    def close(self) -> None:
        if self.process.poll() is not None:
            return
        try:
            self.process.terminate()
            self.process.wait(timeout=2)
        except subprocess.TimeoutExpired:
            self.process.kill()
            self.process.wait()
