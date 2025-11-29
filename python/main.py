import sys
from PyQt6.QtCore import Qt, QTimer, QSettings, QByteArray
from PyQt6.QtWidgets import (
    QApplication, QMainWindow, QWidget, QVBoxLayout, QHBoxLayout,
    QLabel, QComboBox, QPushButton, QTextEdit, QFileDialog, QLineEdit,
    QMenuBar, QMenu, QMessageBox
)
from PyQt6.QtSerialPort import QSerialPort, QSerialPortInfo

APP_ORG = "RFIDTools"
APP_NAME = "RC522Console"
APP_VER = "1.1"
APP_AUTHOR = "Успенский В.В."
FW_EXPECTED_VER = "1.0.0"

BAUDS = [9600, 19200, 38400, 57600, 115200]

BANNER_TIMEOUT_MS = 3500  # ждём баннер дольше (Uno ресет по DTR)


PRESET_CMDS = [
    ("I — Identify", "I"),
    ("D — Diagnostic", "D"),
    ("M — Magic test", "M"),
    ("M2 — Magic test Gen2", "M2"),
    ("R — Read full dump", "R"),
    ("R2 — Read full dump + semantic", "R2"),
    ("P — Print permissions (C-bits)", "P"),
    ("P2 — Print semantic permissions", "P2"),
    ("RB <blk> — Read block", "RB 0"),
    ("RS <sec> — Read sector", "RS 0"),
    ("KS — Show key slots", "KS"),
    ("KF i HEX12 — Fill slot", "KF 0 FFFFFFFFFFFF"),
    ("KCLR — Reset key slots", "KCLR"),
    ("WB <blk> <32HEX> — Write block", "WB 0 00000000000000000000000000000000"),
    ("KLOAD COMMON — Load common keys", "KLOAD COMMON"),
    ("KSCAN — Scan keys", "KSCAN"),
    ("WT <sec> <KA|-> <AB|-> <GP|-> <KB|->", "WT 0 - 000 0 -"),
    ("WUID <8hex> KEEP", "WUID DEADBEEF KEEP"),
    ("WUID <8hex> MANUF <22hex>", "WUID DEADBEEF MANUF 0804006263646566676869"),
    ("WUID <8hex> ZERO", "WUID DEADBEEF ZERO"),
    ("RECOVER — Reset RF & reselect", "RECOVER"),
]

class MainWindow(QMainWindow):
    def __init__(self):
        super().__init__()
        self.setWindowTitle(f"RC522 Console — v{APP_VER}")
        self.resize(1100, 700)

        # ----- Меню -----
        menubar = QMenuBar(self); self.setMenuBar(menubar)
        file_menu = QMenu("Файл", self); menubar.addMenu(file_menu)
        act_open = file_menu.addAction("Открыть")
        act_save = file_menu.addAction("Сохранить")
        file_menu.addSeparator()
        act_close = file_menu.addAction("Закрыть")

        help_menu = QMenu("Справка", self); menubar.addMenu(help_menu)
        act_help = help_menu.addAction("Хелп (команды)")
        act_about = help_menu.addAction("О программе")

        # ----- Верх: порт/скорость + пресеты -----
        top = QWidget(); top_l = QHBoxLayout(top)
        top_l.setContentsMargins(8,8,8,0); top_l.setSpacing(8)

        self.port_label = QLabel("Порт:"); self.port_combo = QComboBox()
        self._ports_snapshot = []
        self.refresh_ports()

        self.baud_label = QLabel("Скорость:"); self.baud_combo = QComboBox()
        for b in BAUDS: self.baud_combo.addItem(str(b), b)

        self.preset_label = QLabel("Команда:")
        self.preset_combo = QComboBox()
        for title, cmd in PRESET_CMDS: self.preset_combo.addItem(title, cmd)

        self.cmd_edit = QLineEdit(); self.cmd_edit.setPlaceholderText("Строка команды")
        self.send_btn = QPushButton("Отправить")

        top_l.addWidget(self.port_label); top_l.addWidget(self.port_combo, 1)
        top_l.addWidget(self.baud_label); top_l.addWidget(self.baud_combo)
        top_l.addSpacing(12)
        top_l.addWidget(self.preset_label); top_l.addWidget(self.preset_combo, 2)
        top_l.addWidget(self.cmd_edit, 3); top_l.addWidget(self.send_btn)

        # ----- Панель кнопок (пока активна только «Идент») -----
        cmd = QWidget(); cmd_l = QHBoxLayout(cmd)
        cmd_l.setContentsMargins(8,4,8,0); cmd_l.setSpacing(8)

        self.btn_ident = QPushButton("Идент")
        self.btn_diag  = QPushButton("Диаг")
        self.btn_read  = QPushButton("Чтение")
        self.btn_write = QPushButton("Запись")
        self.btn_compare = QPushButton("Сравнение")
        self.btn_clone = QPushButton("Клон")
        self.btn_reset = QPushButton("Сброс")

        for b in [self.btn_ident, self.btn_diag, self.btn_read, self.btn_write, self.btn_compare, self.btn_clone, self.btn_reset]:
            b.setEnabled(False); cmd_l.addWidget(b)
        self.btn_ident.setEnabled(True)

        # ----- Лог (человекочитаемый) -----
        self.log = QTextEdit(); self.log.setReadOnly(True)
        #self.log.setPlaceholderText("Здесь будут сообщения о действиях и результатах…")
        self.log.setLineWrapMode(QTextEdit.LineWrapMode.NoWrap)

        # ----- Центр -----
        central = QWidget(); lay = QVBoxLayout(central)
        lay.setContentsMargins(8,8,8,8); lay.setSpacing(8)
        lay.addWidget(top); lay.addWidget(cmd); lay.addWidget(self.log, 1)
        self.setCentralWidget(central)

        # ----- Сериал и авто-скан -----
        self.ser = QSerialPort(self)
        self.ser.readyRead.connect(self._on_ready_read)
        self.ser.errorOccurred.connect(self._on_serial_error)

        self.buf = QByteArray()
        self.await_version = False
        self.pending_cmd = None
        self.ident_info = {}

        self.connect_attempts = 0
        self.MAX_ATTEMPTS = 3
        self.banner_failures = 0          # <— добавили счётчик таймаутов баннера
        self.connecting_now = False       # <— чтобы не открывать порт повторно, пока ждём баннер

        self.capture_tag = None      # 'RS' | 'M' | 'M2' | др.
        self.capture_lines = []
        self.capture_arg = None      # например номер сектора для RS
        self.last_result = None      # последняя строка RESULT: для M/M2

        self._r2_cur = None     # текущий сектор: dict
        self._r2_list = []      # накопленные сектора
        self._r2_errs = 0

        self.key_labels = {}   # {"FF..": "FF FF FF FF FF FF", ...}
        self.ks_slots = {}     # {0: {"hex":"..", "label":".."}, ...}

        self.auto_timer = QTimer(self)
        self.auto_timer.setInterval(1000)
        self.auto_timer.timeout.connect(self._auto_tick)

        # Настройки
        self.load_settings()

        # Сигналы UI
        self.preset_combo.currentIndexChanged.connect(self.on_preset_changed)
        self.send_btn.clicked.connect(self.on_send_clicked)
        self.btn_ident.clicked.connect(self.do_ident)
        self.btn_diag.clicked.connect(lambda: self.send_user_cmd("D", "Диагностика"))
        self.btn_read.clicked.connect(lambda: self.send_user_cmd("R", "Чтение полного дампа"))
        self.btn_write.clicked.connect(lambda: self.send_user_cmd("WB 0 00000000000000000000000000000000", "Запись блока (пример)"))
        self.btn_compare.clicked.connect(lambda: self.send_user_cmd("R2", "Чтение полного дампа + права (пример)"))
        self.btn_clone.clicked.connect(lambda: self.send_user_cmd("WT 0 - 000 0 -", "Запись сектора (пример)"))
        self.btn_reset.clicked.connect(lambda: self.send_user_cmd("RECOVER", "Сброс RF/Reselect"))

        self.port_combo.currentTextChanged.connect(self.on_port_or_baud_changed)
        self.baud_combo.currentIndexChanged.connect(self.on_port_or_baud_changed)

        act_open.triggered.connect(self.do_open)
        act_save.triggered.connect(self.do_save)
        act_close.triggered.connect(self.close)
        act_help.triggered.connect(self.show_help)
        act_about.triggered.connect(self.show_about)

        self.on_preset_changed(self.preset_combo.currentIndex())

        # Старт автопоиска
        self.auto_timer.start()
        self.try_autoconnect()

    # ---------- Настройки ----------
    def load_settings(self):
        s = QSettings(APP_ORG, APP_NAME)
        g = s.value("win/geometry", None)
        if isinstance(g, QByteArray): self.restoreGeometry(g)
        last_port = s.value("serial/port", "", str)
        last_baud = int(s.value("serial/baud", 115200))
        self.refresh_ports()
        if last_port:
            i = self.port_combo.findText(last_port)
            if i >= 0: self.port_combo.setCurrentIndex(i)
        idxb = self.baud_combo.findData(last_baud)
        self.baud_combo.setCurrentIndex(idxb if idxb>=0 else self.baud_combo.findData(115200))

    def closeEvent(self, e):
        s = QSettings(APP_ORG, APP_NAME)
        s.setValue("win/geometry", self.saveGeometry())
        s.setValue("serial/port", self.port_combo.currentText())
        s.setValue("serial/baud", self.baud_combo.currentData())
        super().closeEvent(e)

    # ---------- Порты / Автоподключение ----------
    def _current_ports_list(self):
        return [p.systemLocation() for p in QSerialPortInfo.availablePorts()]

    def refresh_ports(self):
        current = self.port_combo.currentText() if self.port_combo.count() else ""
        ports = self._current_ports_list()
        changed = (ports != self._ports_snapshot)
        self._ports_snapshot = ports[:]

        self.port_combo.blockSignals(True)
        self.port_combo.clear()
        self.port_combo.addItems(ports)
        if current:
            i = self.port_combo.findText(current)
            if i >= 0: self.port_combo.setCurrentIndex(i)
        self.port_combo.blockSignals(False)

        # если список портов поменялся — даём ещё 3 попытки
        if changed:
            self.connect_attempts = 0

    def _auto_tick(self):
        self.refresh_ports()
        if self.ser.isOpen() or self.connecting_now:
            return
        # стоп если лимит попыток или лимит таймаутов баннера
        if self.connect_attempts >= self.MAX_ATTEMPTS or self.banner_failures >= self.MAX_ATTEMPTS:
            return
        self.try_autoconnect()


    def try_autoconnect(self):
        want_port = self.port_combo.currentText()
        baud = self.baud_combo.currentData()
        tried = False

        if want_port:
            tried = True
            if self._connect_serial(want_port, baud):
                return

        if not tried:
            for p in QSerialPortInfo.availablePorts():
                if self._connect_serial(p.systemLocation(), baud):
                    i = self.port_combo.findText(p.systemLocation())
                    if i >= 0: self.port_combo.setCurrentIndex(i)
                    return

        # попытка не удалась
        self.connect_attempts += 1
        if self.connect_attempts == 1:
            self._log_info("Пробую подключиться…")
        elif self.connect_attempts <= self.MAX_ATTEMPTS:
            self._log_info(f"Повторная попытка подключения ({self.connect_attempts}/{self.MAX_ATTEMPTS})")

    def on_port_or_baud_changed(self):
        # сбрасываем счётчик попыток при ручном изменении
        self.connect_attempts = 0
        if self.ser.isOpen():
            self.ser.close()
        self._connect_serial(self.port_combo.currentText(), self.baud_combo.currentData())

    def _connect_serial(self, port, baud):
        if not port:
            return False
        if self.connecting_now:
            return False
        self.connecting_now = True

        self.ser.setPortName(port)
        self.ser.setBaudRate(baud)
        ok = self.ser.open(QSerialPort.OpenModeFlag.ReadWrite)
        if ok:
            # Сбросить буфер и подождать баннер прошивки
            self.buf.clear()
            self.await_version = True
            self.pending_cmd = None
            self.ident_info.clear()

            # На некоторых драйверах полезно явно поднять линии:
            try:
                self.ser.setDataTerminalReady(True)
                self.ser.setRequestToSend(True)
            except Exception:
                pass

            # Старт ожидания баннера
            QTimer.singleShot(BANNER_TIMEOUT_MS, self._version_timeout)
            return True

        self.connecting_now = False
        return False

    def _version_timeout(self):
        if not self.await_version:
            return
        self.await_version = False
        self.banner_failures += 1
        self._log_error("Ошибка подключения: не получен баннер прошивки")
        if self.ser.isOpen():
            self.ser.close()
        self.connecting_now = False


    # ---------- Отправка команд ----------
    def on_preset_changed(self, idx):
        cmd = self.preset_combo.currentData()
        self.cmd_edit.setText(cmd or "")

    def on_send_clicked(self):
        text = self.cmd_edit.text().strip()
        if text:
            self.send_user_cmd(text, f"Команда: {text}")

    def send_user_cmd(self, line: str, human_label: str):
        self._log_info(human_label)
        self.pending_cmd = line.split()[0].upper() if line else None
        if self.pending_cmd != "I": 
            self.ident_info.clear()
        self._write_line(line)

    def do_ident(self):
        self._log_info("Идентификация карты")
        self.pending_cmd = "I"
        self.ident_info.clear()
        self._write_line("I")

    def _write_line(self, line: str):
        if not self.ser.isOpen():
            self._log_error("Порт не открыт")
            return
        if not line.endswith("\n"): line += "\n"
        self.ser.write(line.encode("ascii", errors="ignore"))

    # ----------Вспомогательные функции ----------
    def _r2_flush_sector(self):
        """Вывести в лог накопленный сектор R2 в человеко-понятном виде."""
        s = self._r2_cur
        if not s: return
        sec = s.get("sec","?")
        auth = s.get("auth","?")
        blks = s.get("blocks", [])
        perms = s.get("perms", [])

        self._log_ok(f"Сектор {sec} — доступ {auth}")
        # данные блоков (как есть)
        if blks:
            self.log.append("\n".join(blks))
        # права в компактном русском виде
        if perms:
            self.log.append("Права:")
            self.log.append("\n".join(perms))

    # ---------- Приём / Парсер ----------
    def _on_ready_read(self):
        self.buf += self.ser.readAll()
        while True:
            i = self.buf.indexOf(b"\n")
            if i < 0: break
            line = bytes(self.buf[:i]).decode("utf-8", errors="ignore").rstrip("\r")
            self.buf.remove(0, i+1)
            self._consume_line(line.strip())

    def _consume_line(self, ls: str):
        # Рукопожатие: ждём ровно "OK VERSION 1.0.0"
        if self.await_version:
            if ls.startswith("OK VERSION "):
                ver = ls.split("OK VERSION ",1)[1].strip()
                self.await_version = False
                self.banner_failures = 0
                self.connect_attempts = 0
                self.connecting_now = False
                if ver == FW_EXPECTED_VER:
                    self._log_ok(f"Подключение установлено (прошивка {ver})")
                else:
                    self._log_error(f"Ожидалась версия {FW_EXPECTED_VER}, получено {ver}")
                    if self.ser.isOpen(): 
                        self.ser.close()
                    self.connecting_now = False
            # Остальные строки баннера (список команд) во время рукопожатия — игнорируем,
            # чтобы не захламлять лог.
            return

        # -----------------------------------Парсер «Идент»---------------------------------------
        if self.pending_cmd == "I":
            if ls.startswith("OK UID:"):
                self.ident_info["uid"] = ls.split("OK UID:",1)[1].strip(); return
            if ls.startswith("SAK:"):
                self.ident_info["sak"] = ls.split("SAK:",1)[1].strip(); return
            if ls.startswith("Type:"):
                self.ident_info["type"] = ls.split("Type:",1)[1].strip()
                uid = self.ident_info.get("uid","?"); sak = self.ident_info.get("sak","?"); ty = self.ident_info.get("type","?")
                self._log_ok(f"Карта:\n   UID: {uid};\n   SAK: {sak};\n   Тип: {ty}")
                for b in [self.btn_diag, self.btn_read, self.btn_write, self.btn_compare, self.btn_clone, self.btn_reset]:
                    b.setEnabled(True)
                self.pending_cmd = None
                return
            if ls.startswith("ERR"):
                self._log_error(f"Идентификация: {ls}"); self.pending_cmd = None; return
            return  # игнор прочего
        
        # Парсер "D"
        if self.pending_cmd == "D":
            if ls == "OK DIAG":
                self.ident_info.clear()
                return
            if ls.startswith("UID:"):
                self.ident_info["uid"] = ls.split("UID:",1)[1].strip(); return
            if ls.startswith("UID size:"):
                self.ident_info["usize"] = ls.split("UID size:",1)[1].strip(); return
            if ls.startswith("ATQA:"):
                self.ident_info["atqa"] = ls.split("ATQA:",1)[1].strip(); return
            if ls.startswith("SAK bits:"):
                self.ident_info["sakbits"] = ls.split("SAK bits:",1)[1].strip(); return
            if ls.startswith("SAK:"):
                self.ident_info["sak"] = ls.split("SAK:",1)[1].strip(); return
            if ls.startswith("Type:"):
                self.ident_info["type"] = ls.split("Type:",1)[1].strip(); return
            if ls.startswith("MagicUID:"):
                self.ident_info["magic"] = ls.split("MagicUID:",1)[1].strip()
                info = self.ident_info
                self._log_ok(
                    "Диагностика: "
                    f"\n    UID: {info.get('uid','?')};\n    Размер: {info.get('usize','?')}; "
                    f"\n    ATQA: {info.get('atqa','?')};\n    SAK: {info.get('sak','?')} ({info.get('sakbits','?')}); "
                    f"\n    Тип: {info.get('type','?')};\n    MagicUID: {info.get('magic','?')}"
                )
                self.pending_cmd = None
                return
            if ls.startswith("ERR"):
                self._log_error(f"Диагностика: {ls}"); self.pending_cmd = None; return
            return
        
        # Парсер "M"
        if self.pending_cmd == "M":
            if ls == "OK MAGIC TEST BEGIN":
                self.capture_tag = "M"; self.capture_lines = []; self.last_result = None
                return
            if self.capture_tag == "M":
                if ls.startswith("RESULT:"): self.last_result = ls
                if ls == "OK MAGIC TEST END":
                    if self.last_result:
                        self._log_ok(f"Magic test:\n    {self.last_result}")
                    else:
                        self._log_ok("Magic test завершён")
                    self.pending_cmd = None
                    self.capture_tag = None; self.capture_lines = []; self.last_result = None
                    return
                return
            
            if ls.startswith("ERR"):
                # не завершаем, ждём RESULT:, но покажем ошибку
                self._log_error(ls); 
                return

         # Парсер "M2" (Gen2)   
        if self.pending_cmd == "M2":
            # возможны строки UID/SAK/Type/ERR...
            if ls.startswith("RESULT:"):
                self._log_ok(f"Magic Gen2:\n    {ls}")
                self.pending_cmd = None
                return
            if ls == "OK MAGIC TEST GEN2 BEGIN":
                self.capture_tag = "M2"; self.last_result = None; return
            if self.capture_tag == "M2":
                if ls.startswith("RESULT:"): self.last_result = ls; return
                if ls == "OK MAGIC TEST GEN2 END":
                    self._log_ok(f"Magic Gen2 test:\n    {self.last_result or 'завершён'}")
                    self.pending_cmd = None
                    self.capture_tag = None; self.last_result = None
                    return
            if ls.startswith("ERR"):
                # не завершаем, ждём RESULT:, но покажем ошибку
                self._log_error(ls); 
                return

        # Парсер "RS" (чтение сектора)
        if self.pending_cmd == "RS":  
            if ls.startswith("OK RS END"):
                if self.capture_tag != "RS":   # ← если уже закрыли по 4 блокам — игнор
                    return
                sec = self.capture_arg or "?"
                self._log_ok(f"Сектор {sec} считан:")
                if self.capture_lines:
                    self.log.append("\n".join(self.capture_lines))
                self.capture_tag = None; self.capture_lines = []; self.capture_arg = None
                self.pending_cmd = None
                return

            if ls.startswith("OK RS"):
                # Старт чтения: "OK RS 1" или "OK RS 1:"
                self.capture_tag = "RS"
                self.capture_lines = []
                self.capture_arg = None
                parts = ls.replace(":", " ").split()
                if len(parts) >= 3:
                    self.capture_arg = parts[2]
                return

            if self.capture_tag == "RS":
                if ls.startswith("Blk "):
                    self.capture_lines.append(ls)
                    # fail-safe: если END не придёт — завершаем по 4 блокам
                    if len(self.capture_lines) >= 4:
                        sec = self.capture_arg or "?"
                        self._log_ok(f"Сектор {sec} считан:")
                        self.log.append("\n".join(self.capture_lines))
                        self.capture_tag = None; self.capture_lines = []; self.capture_arg = None
                        self.pending_cmd = None
                    return
                if ls.startswith("ERR"):
                    self._log_error(ls)
                    self.capture_tag = None; self.capture_lines = []; self.capture_arg = None
                    self.pending_cmd = None
                    return
                return
            
            if ls.startswith("ERR"):
                # не завершаем, ждём RESULT:, но покажем ошибку
                self._log_error(ls); 
                return

        # Парсер "RB" (чтение блока)
        if ls.startswith("OK RB "):
            # Формат: "OK RB <blk>: <32HEX>"
            head, _, data = ls.partition(":")
            parts = head.split()  # ["OK","RB","<blk>"]
            blk = parts[2] if len(parts) >= 3 else "?"
            self._log_ok(f"Блок {blk} считан")
            blk_disp = blk
            try:
                blk_disp = f"{int(blk):02d}"
            except:
                pass
            self.log.append(f"Blk {blk_disp}: {data.strip()}")
            if self.pending_cmd == "RB":
                self.pending_cmd = None
            return

        # Ошибки прямо в ответ на RB
        if self.pending_cmd == "RB" and ls.startswith("ERR"):
            self._log_error(ls)
            self.pending_cmd = None
            return
        
        # --------------------Парсер "R" (чтение полного дампа)-------------------------
        if self.pending_cmd == "R":
            if ls == "OK DUMP BEGIN":
                # помечаем ожидаемую команду (если её ставит вызывающий код — не страшно)
                self.pending_cmd = "R"
                self.capture_tag = "R"
                self.capture_lines = []
                self.capture_arg = None
                self._r_errs = 0           # счётчик ошибок в дампе
                return

            # сбор строк дампа
            if self.capture_tag == "R":
                # фиксируем полезные строки; считаем ошибки
                if ls.startswith("[Sector ") or ls.startswith("Blk ") \
                or ls.startswith("Auth: ") or ls.startswith("Perms C-bits:") \
                or ls.startswith("C-bits:"):
                    self.capture_lines.append(ls)
                    return
                if ls.startswith("ERR"):
                    self.capture_lines.append(ls)
                    self._r_errs += 1
                    return
                if ls == "OK DUMP END":
                    # финал: один человеко-понятный заголовок + сам дамп
                    if self._r_errs:
                        self._log_ok(f"Полный дамп считан (с предупреждениями: {self._r_errs})")
                    else:
                        self._log_ok("Полный дамп считан")
                    if self.capture_lines:
                        self.log.append("\n".join(self.capture_lines))
                    # сброс состояния
                    self.capture_tag = None
                    self.capture_lines = []
                    self.capture_arg = None
                    self.pending_cmd = None
                    self._r_errs = 0
                    return
                # прочее во время дампа игнорируем
                return
            
            if ls.startswith("ERR"):
                # не завершаем, ждём RESULT:, но покажем ошибку
                self._log_error(ls); 
                return
        
        # -------------------Парсер "R2" (чтение полного дампа с правами)------------------
        if self.pending_cmd == "R2":
            if ls == "OK DUMP2 BEGIN":
                self.pending_cmd = "R2"
                self.capture_tag = "R2"
                self._r2_list.clear()
                self._r2_cur = None
                self._r2_errs = 0
                return

            if self.capture_tag == "R2":
                # Начало сектора: "[Sector NN] Auth: KeyA FF.." (в твоём коде две строки, но бывает и одной)
                if ls.startswith("[Sector "):
                    # если предыдущий сектор был — выведем его
                    if self._r2_cur: 
                        self._r2_flush_sector()
                        self._r2_list.append(self._r2_cur)
                    # вытащим номер
                    try:
                        sec = ls.split("[Sector ",1)[1].split("]",1)[0].strip()
                    except:
                        sec = "?"
                    # вытащим Auth, если есть
                    auth = "?"
                    if "Auth:" in ls:
                        auth = ls.split("Auth:",1)[1].strip()
                    self._r2_cur = {"sec": sec, "auth": auth, "blocks": [], "perms": []}
                    return

                if ls.startswith("Auth: "):
                    if self._r2_cur:
                        self._r2_cur["auth"] = ls.replace("Auth: ", "").strip()
                    return

                # Блоки данных
                if ls.startswith("Blk "):
                    if self._r2_cur:
                        self._r2_cur["blocks"].append(ls)
                    return

                # Контролька/права: "C-bits: ..." + строки B0/B1/B2/TR...
                if ls.startswith("C-bits:"):
                    if self._r2_cur:
                        # Можно не засорять лог «C-bits: Perms ...», но сохраним ради полноты:
                        self._r2_cur["perms"].append(ls)
                    return

                # Семантические права — три строки для B0..B2 и три строки для TR (TR + 2 подстроки)
                if (ls.startswith("B0:") or ls.startswith("B1:") or ls.startswith("B2:")
                    or ls.startswith("TR:") or ls.startswith("AB  ") or ls.startswith("KeyB")):
                    if self._r2_cur:
                        self._r2_cur["perms"].append(ls)
                    return

                # Ошибки
                if ls.startswith("ERR"):
                    self._r2_errs += 1
                    if self._r2_cur:
                        # Привяжем ошибку к текущему сектору
                        self._r2_cur["perms"].append(ls)
                    else:
                        # Если вне сектора — просто в общий лог
                        self._log_error(ls)
                    return

                # Конец дампа
                if ls == "OK DUMP2 END":
                    # добросим последний сектор
                    if self._r2_cur:
                        self._r2_flush_sector()
                        self._r2_list.append(self._r2_cur)
                    # Итог
                    if self._r2_errs:
                        self._log_ok(f"Полный дамп + права считаны (с предупреждениями: {self._r2_errs})")
                    else:
                        self._log_ok("Полный дамп + права считаны")
                    # сброс
                    self.capture_tag = None
                    self._r2_cur = None
                    self._r2_list.clear()
                    self._r2_errs = 0
                    self.pending_cmd = None
                    return

                # Остальное во время R2 игнорируем
                return
            
            if ls.startswith("ERR"):
                # не завершаем, ждём RESULT:, но покажем ошибку
                self._log_error(ls); 
                return
        
        # ---------------------------Парсер "P" (права C-битов)------------------------------
        if self.pending_cmd == "P":
            if ls == "OK PERMS BEGIN":
                self.pending_cmd = "P"
                self.capture_tag = "P"
                self.capture_lines = []
                self._p_errs = 0
                return

            if self.capture_tag == "P":
                # Успешная строка сектора, формат:
                # "[Sector NN] Perms C-bits: B0=... B1=... B2=... TR3=...  [INV=OK]"
                if ls.startswith("[Sector "):
                    self.capture_lines.append(ls)
                    return

                # Ошибки по сектору
                if ls.startswith("ERR"):
                    self._p_errs += 1
                    self.capture_lines.append(ls)
                    return

                # Завершение
                if ls == "OK PERMS END":
                    if self._p_errs:
                        self._log_ok(f"Права (C-биты) считаны (с предупреждениями: {self._p_errs})")
                    else:
                        self._log_ok("Права (C-биты) считаны:")
                    if self.capture_lines:
                        self.log.append("\n".join(self.capture_lines))
                    # сброс состояния
                    self.capture_tag = None
                    self.capture_lines = []
                    self.pending_cmd = None
                    self._p_errs = 0
                    return

                # Прочее во время P игнорируем
                return
            
            if ls.startswith("ERR"):
                # не завершаем, ждём RESULT:, но покажем ошибку
                self._log_error(ls); 
                return
        
        # --------------------------Парсер "P2" (семантические права)--------------------------
        if self.pending_cmd == "P2":
            if ls == "OK PERMS2 BEGIN":
                self.pending_cmd = "P2"
                self.capture_tag = "P2"
                self._p2_cur = None          # текущий сектор: dict
                self._p2_errs = 0
                return

            if self.capture_tag == "P2":
                # Начало сектора: "[Sector NN]"
                if ls.startswith("[Sector "):
                    # если предыдущий сектор был — выведем его
                    if self._p2_cur:
                        # вывод сектора
                        sec = self._p2_cur.get("sec","?")
                        self._log_ok(f"Сектор {sec}: права (семантика)")
                        # Данные по B0..B2
                        for k in ("B0","B1","B2"):
                            if k in self._p2_cur:
                                self.log.append(f"{k}: {self._p2_cur[k]}")
                        # Trailer строки (TR/AB/KeyB)
                        for k in ("TR","AB","KeyB"):
                            if k in self._p2_cur:
                                self.log.append(self._p2_cur[k])
                        self.log.append("")  # пустая строка-разделитель

                    # создать новый сектор
                    try:
                        sec = ls.split("[Sector ",1)[1].split("]",1)[0].strip()
                    except:
                        sec = "?"
                    self._p2_cur = {"sec": sec}
                    return

                # Строки с правами на data-блоки: "  B0: R=... W=... Val[INC=... D/T/R=...]"
                if ls.lstrip().startswith("B0:") or ls.lstrip().startswith("B1:") or ls.lstrip().startswith("B2:"):
                    key = ls.lstrip()[:2]  # "B0" / "B1" / "B2"
                    if self._p2_cur:
                        # сохраним всё после двоеточия как есть (читаемо для человека)
                        self._p2_cur[key] = ls.lstrip()[4:].strip()  # "R=... W=... Val[...]"
                    return

                # Строки трейлера: TR/AB/KeyB
                if ls.lstrip().startswith("TR:") or ls.lstrip().startswith("AB") or ls.lstrip().startswith("KeyB"):
                    if self._p2_cur:
                        l = ls.lstrip()
                        if l.startswith("TR:"):
                            self._p2_cur["TR"] = l
                        elif l.startswith("AB"):
                            self._p2_cur["AB"] = l
                        elif l.startswith("KeyB"):
                            self._p2_cur["KeyB"] = l
                    return

                # Ошибки сектора
                if ls.lstrip().startswith("ERR"):
                    self._p2_errs += 1
                    if self._p2_cur:
                        # привяжем к текущему сектору
                        self._p2_cur["ERR"] = ls
                    else:
                        self._log_error(ls)
                    return

                # Конец отчёта
                if ls == "OK PERMS2 END":
                    # добросим последний сектор
                    if self._p2_cur:
                        sec = self._p2_cur.get("sec","?")
                        self._log_ok(f"Сектор {sec}: права (семантика)")
                        for k in ("B0","B1","B2"):
                            if k in self._p2_cur:
                                self.log.append(f"{k}: {self._p2_cur[k]}")
                        for k in ("TR","AB","KeyB"):
                            if k in self._p2_cur:
                                self.log.append(self._p2_cur[k])
                        if "ERR" in self._p2_cur:
                            self._log_error(self._p2_cur["ERR"])
                        self.log.append("")

                    # итог
                    if self._p2_errs:
                        self._log_ok(f"Права (семантика) считаны (с предупреждениями: {self._p2_errs})")
                    else:
                        self._log_ok("Права (семантика) считаны")

                    # сброс
                    self.capture_tag = None
                    self.pending_cmd = None
                    self._p2_cur = None
                    self._p2_errs = 0
                    return

                # Прочее во время P2 игнорируем
                return
            
            if ls.startswith("ERR"):
                # не завершаем, ждём RESULT:, но покажем ошибку
                self._log_error(ls); 
                return
        
        # ---------------------Парсер "KS" (слоты ключей)--------------------
        if ls == "OK KEYS":
            self.pending_cmd = "KS"
            self.capture_tag = "KS"
            self.ks_slots = {}
            return

        if self.capture_tag == "KS":
            # Строка слота: "Slot i: AA BB CC DD EE FF  [NAME]"
            if ls.startswith("Slot "):
                try:
                    # отделим "Slot i" от остального
                    left, right = ls.split(":", 1)
                    idx = int(left.split()[1])
                    # right = " AA BB ...  [NAME]"
                    parts = right.strip().split("  [", 1)
                    hex6 = parts[0].strip()                    # "AA BB CC DD EE FF"
                    label = parts[1].rstrip("]") if len(parts)>1 else "?"
                    self.ks_slots[idx] = {"hex": hex6, "label": label}
                    # пополним словарь меток → 6 байт (пригодится для R2, P2 и т.п.)
                    self.key_labels[label] = hex6
                except Exception:
                    pass
                return

            if ls == "OK KEYS END":
                # Короткий человеко-понятный вывод
                if self.ks_slots:
                    lines = []
                    for i in range(8):
                        if i in self.ks_slots:
                            rec = self.ks_slots[i]
                            lines.append(f"Слот {i}: {rec['hex']}  [{rec['label']}]")
                        else:
                            lines.append(f"Слот {i}: --")
                    self._log_ok("Слоты ключей:")
                    self.log.append("\n".join(lines))
                else:
                    self._log_ok("Слоты ключей: пусто")
                # сброс
                self.capture_tag = None
                self.pending_cmd = None
                return

            # Прочее во время KS игнорируем
            return
        
        # -------------------------------Парсер "KF" (заполнение слота ключа)--------------------------------------
        if ls.startswith("ERR KF"):
            self._log_error(ls)
            if self.pending_cmd == "KF": self.pending_cmd = None
            return

        if ls.startswith("OK KF "):
            # Формат: "OK KF <idx>: AA BB CC DD EE FF  [LABEL]"
            try:
                head, rest = ls.split(": ", 1)          # "OK KF 3", "AA ..  [LABEL]"
                idx = int(head.split()[2])
                hex6, label = rest.split("  [", 1)
                hex6  = hex6.strip()
                label = label.rstrip("]").strip()
                # Обновим кэш слотов и меток
                self.ks_slots[idx] = {"hex": hex6, "label": label}
                self.key_labels[label] = hex6
                self._log_ok(f"Слот {idx} обновлён: {hex6} [{label}]")
            except Exception:
                self._log_ok(ls)  # на всякий случай просто покажем строку
            if self.pending_cmd == "KF": self.pending_cmd = None
            return
        
        # ----------------------------Парсер "KCLR" (очистка слотов ключей)------------------------------------
        if ls == "OK KCLR":
            self._log_ok("Слоты ключей сброшены к значениям по умолчанию")
            # подтянем актуальные значения слотов
            self.pending_cmd = "KS"
            self._write_line("KS")
            return
        
        # -----------------------------Парсер "WB" (запись блока)--------------------------------
        if self.pending_cmd == "WB":
            if ls.startswith("ERR WB "):
                # Возможные: ERR WB args | blkRange | trailerUseWT | hexFmt
                # Примеры:   "ERR WB blkRange", "ERR WB trailerUseWT"
                self._log_error(ls.replace("ERR WB", "Ошибка WB"))
                if self.pending_cmd == "WB": self.pending_cmd = None
                return

            if ls == "ERR Auth":
                # Не прошла аутентификация к блоку
                if self.pending_cmd == "WB":
                    self._log_error("WB: ошибка аутентификации (нет подходящего ключа)")
                    self.pending_cmd = None
                return

            if ls == "ERR ReadTrailer":
                if self.pending_cmd == "WB":
                    self._log_error("WB: не удалось прочитать трейлер сектора")
                    self.pending_cmd = None
                return

            if ls.startswith("ERR Forbidden"):
                # Формат прошивки: ERR Forbidden (W=<perm>, auth=A|B)
                msg = ls.replace("ERR Forbidden", "WB: запись запрещена")
                self._log_error(msg)
                if self.pending_cmd == "WB": self.pending_cmd = None
                return

            if ls.startswith("ERR Write:"):
                # ERR Write: <код>
                code = ls.split("ERR Write:",1)[1].strip()
                self._log_error(f"WB: ошибка записи (код {code})")
                if self.pending_cmd == "WB": self.pending_cmd = None
                return

            if ls.startswith("OK WB "):
                # Пример: "OK WB 05 via KeyA FF.."
                try:
                    # вытащим номер блока и способ
                    # часть до " via " — содержит номер блока
                    left, via = ls.split(" via ", 1)   # left="OK WB 05", via="KeyA FF.."
                    blk = left.split()[2]
                    self._log_ok(f"Блок {blk} записан ({via})")
                except Exception:
                    self._log_ok(ls)
                if self.pending_cmd == "WB": self.pending_cmd = None
                return
            
            if ls.startswith("ERR"):
                # не завершаем, ждём RESULT:, но покажем ошибку
                self._log_error(ls); 
                return
        
        # -------------------------------Парсер "KLOAD COMMON" (загрузка общих ключей)--------------------
        if ls.startswith("ERR KLOAD"):
            # ERR KLOAD arg
            self._log_error("KLOAD: неверный аргумент (допустимо только COMMON)")
            if self.pending_cmd == "KLOAD": 
                self.pending_cmd = None
            return

        if ls.startswith("OK KLOAD COMMON"):
            self._log_ok("Ключи COMMON загружены в слоты")
            if self.pending_cmd == "KLOAD": 
                self.pending_cmd = None
            return
        
        # ---------------------------Парсер "KSCAN" (сканирование ключей)----------------------------
        
        if ls == "OK KSCAN BEGIN":
            self.capture_tag = "KSCAN"
            self.pending_cmd = "KSCAN"
            self.kscan_rows = {}   # {sec:int: {"A": "slot0/FF..", "B": "--"}}
            return

        if ls.startswith("ERR NoCard"):
            if self.pending_cmd == "KSCAN":
                self._log_error("KSCAN: карта не обнаружена")
                self.pending_cmd = None
                self.capture_tag = None
            return

        if self.capture_tag == "KSCAN":
            if ls.startswith("SEC "):
                # Формат: "SEC 00: A=slot0/FF..  B=--"
                try:
                    head, rest = ls.split(":", 1)              # "SEC 00", " A=...,  B=..."
                    sec = int(head.split()[1])
                    # разберём A=..., B=...
                    partA, partB = rest.strip().split("  B=")
                    aval = partA.split("A=")[1].strip()
                    bval = partB.strip()
                    self.kscan_rows[sec] = {"A": aval, "B": bval}
                except Exception:
                    pass
                return

            if ls == "OK KSCAN END":
                # Сводный человеко-понятный вывод
                if self.kscan_rows:
                    lines = []
                    for sec in range(16):
                        rec = self.kscan_rows.get(sec, {"A":"--","B":"--"})
                        lines.append(f"Сектор {sec:02d}: A={rec['A']}  B={rec['B']}")
                    self._log_ok("Результат KSCAN:")
                    self.log.append("\n".join(lines))
                else:
                    self._log_ok("KSCAN: нет данных")
                self.pending_cmd = None
                self.capture_tag = None
                return
            
        # ---------------------------Парсер "WT" (запись трейлера сектора)----------------------------
        if self.pending_cmd == "WT":
            if ls.startswith("ERR WT "):
                # ERR WT args | secRange
                if "args" in ls:      self._log_error("WT: неверные аргументы (ожидалось: WT <sec> <KA|-> <AB|-> <GP|-> <KB|->)")
                elif "secRange" in ls:self._log_error("WT: сектор вне диапазона 0..15")
                if self.pending_cmd == "WT": self.pending_cmd = None
                return

            if ls == "ERR Auth":
                if self.pending_cmd == "WT":
                    self._log_error("WT: нет подходящего ключа для аутентификации трейлера")
                    self.pending_cmd = None
                return

            if ls == "ERR ReadTrailer":
                if self.pending_cmd == "WT":
                    self._log_error("WT: не удалось прочитать текущий трейлер")
                    self.pending_cmd = None
                return

            if ls == "WARN AB_INV (current)":
                # Не завершаем команду — это предупреждение, продолжаем ждать итог
                self._log_warn("WT: предупреждение — в текущем трейлере бит-инверты некорректны")
                return

            # Ошибки формата полей
            if ls == "ERR KA hex":
                self._log_error("WT: KeyA — неверный HEX (нужно 12 hex-символов)"); 
                if self.pending_cmd == "WT": self.pending_cmd = None; 
                return
            if ls == "ERR AB hex":
                self._log_error("WT: Access Bits — неверный HEX (нужно 6 hex-символов)"); 
                if self.pending_cmd == "WT": self.pending_cmd = None; 
                return
            if ls == "ERR GP hex":
                self._log_error("WT: GPB — неверный HEX (нужен 1 байт)"); 
                if self.pending_cmd == "WT": self.pending_cmd = None; 
                return
            if ls == "ERR KB hex":
                self._log_error("WT: KeyB — неверный HEX (нужно 12 hex-символов)"); 
                if self.pending_cmd == "WT": self.pending_cmd = None; 
                return

            # Запреты по правам
            if ls == "ERR KA Forbidden":
                self._log_error("WT: запрещено менять KeyA при текущих правах"); 
                if self.pending_cmd == "WT": self.pending_cmd = None; 
                return
            if ls == "ERR KB Forbidden":
                self._log_error("WT: запрещено менять KeyB при текущих правах"); 
                if self.pending_cmd == "WT": self.pending_cmd = None; 
                return

            # Неверные инверты для новых AB
            if ls == "ERR AB_INV (new)":
                self._log_error("WT: неверные инверты Access Bits (AB) — отказ записи"); 
                if self.pending_cmd == "WT": self.pending_cmd = None; 
                return

            # Защита от самоблокировки
            if ls.startswith("ERR SAFE:"):
                self._log_error("WT: защита — KeyB становится читаемым + меняется KeyA (риск потери доступа)")
                if self.pending_cmd == "WT": self.pending_cmd = None
                return

            # Ошибка записи
            if ls.startswith("ERR Write:"):
                code = ls.split("ERR Write:",1)[1].strip()
                self._log_error(f"WT: ошибка записи трейлера (код {code})")
                if self.pending_cmd == "WT": self.pending_cmd = None
                return

            # Успех
            if ls.startswith("OK WT sec "):
                # Пример: "OK WT sec 1 via KeyA FF.."
                try:
                    # вытащим номер сектора и как прошла аутентификация
                    # "...sec <n> via <KeyA|KeyB> <name>"
                    parts = ls.split()
                    sec = parts[3]
                    via = " ".join(parts[5:])  # "KeyA FF.." или "KeyB <имя>"
                    self._log_ok(f"Сектор {sec} — трейлер записан ({via})")
                except Exception:
                    self._log_ok(ls)
                # завершаем ожидание WT, но остаёмся слушать NOTE
                if self.pending_cmd == "WT": self.pending_cmd = None
                return

            # Подсказки от прошивки после успеха
            if ls.startswith("NOTE: KeyA changed"):
                self._log_info("WT: KeyA изменён — обнови соответствующий слот (KF <slot> <KAhex>)")
                return
            if ls.startswith("NOTE: KeyB changed"):
                self._log_info("WT: KeyB изменён — обнови соответствующий слот (KF <slot> <KBhex>)")
                return
            
            if ls.startswith("ERR"):
                # не завершаем, ждём RESULT:, но покажем ошибку
                self._log_error(ls); 
                return
        
        # --------------------------Парсер "WUID" (запись UID)----------------------------------------
        if self.pending_cmd == "WUID" or ls.startswith(("OK WUID", "ERR WUID", "ERR MANUF", "ERR Gen1A", "ERR NEED_MANUF", "ERR Auth", "ERR Write:")):
            # Нормальные «успехи»
            if ls.startswith("OK WUID Gen2 via"):
                via = ls.replace("OK WUID Gen2 via", "").strip()
                self._log_ok(f"UID изменён (Gen2, через {via}). BCC пересчитан.")
                self.pending_cmd = None
                return
            if ls.startswith("OK WUID Gen1A"):
                self._log_ok("UID изменён (Gen1A magic backdoor). BCC пересчитан.")
                self.pending_cmd = None
                return

            # Типовые ошибки из прошивки
            if ls == "ERR WUID args":
                self._log_error("WUID: неверные аргументы. Нужно: WUID <8HEX> [KEEP|MANUF <22HEX>|ZERO]")
                self.pending_cmd = None; return
            if ls == "ERR WUID hex":
                self._log_error("WUID: UID должен быть 8 hex-символов (4 байта)")
                self.pending_cmd = None; return
            if ls == "ERR MANUF hex(22)":
                self._log_error("WUID: MANUF должен быть 22 hex-символа (11 байт)")
                self.pending_cmd = None; return
            if ls == "ERR WUID opt":
                self._log_error("WUID: неизвестная опция (ожидалось KEEP | ZERO | MANUF <22HEX>)")
                self.pending_cmd = None; return
            if ls == "ERR NEED_MANUF":
                self._log_error("WUID: режим KEEP невозможен — нет сохранённого блока 0. Укажи ZERO или MANUF <22HEX>.")
                self.pending_cmd = None; return
            if ls == "ERR Auth":
                self._log_error("WUID: не удалось аутентифицироваться к блоку 0 (Gen2 путь)")
                self.pending_cmd = None; return
            if ls.startswith("ERR Write:"):
                code = ls.split("ERR Write:", 1)[1].strip()
                self._log_error(f"WUID: ошибка записи блока 0 (код {code})")
                self.pending_cmd = None; return
            if ls == "ERR Gen1A 0x40":
                self._log_error("WUID: карта не ответила на 0x40 (7бит) — вероятно, это НЕ magic")
                self.pending_cmd = None; return
            if ls == "ERR Gen1A 0x43":
                self._log_error("WUID: карта не ответила на 0x43 — вероятно, это НЕ magic")
                self.pending_cmd = None; return
            if ls == "ERR WUID write":
                self._log_error("WUID: запись блока 0 в режиме Gen1A не удалась.")
                self.pending_cmd = None; return
            
            if ls.startswith("ERR"):
                # не завершаем, ждём RESULT:, но покажем ошибку
                self._log_error(ls); 
                return

            return
        
        print(f"RECOVER: {ls}")

        # ---------------------Парсер "RECOVER" (перезапуск RF и переселектирование карты)-----------------------------
        if self.pending_cmd == "RECOVER": #or ls.startswith(("OK RECOVER", "ERR NoCard")):
            print(f"RECOVER: {ls}")  # для отладки

            if ls.startswith("OK RECOVER UID:"):
                # вытащим UID как "AA BB CC DD" или другой размер (прошифка печатает по uid.size)
                uid_str = ls.split("OK RECOVER UID:", 1)[1].strip()
                self._log_ok(f"RF перезапущен, карта переселектирована. UID {uid_str}")
                # после успешного RECOVER можно снова активировать базовые кнопки
                for b in [self.btn_diag, self.btn_read, self.btn_write, self.btn_compare, self.btn_clone, self.btn_reset]:
                    b.setEnabled(True)
                self.pending_cmd = None
                return

            if ls.startswith("ERR"):
                self._log_error("RECOVER: карта не обнаружена. Положите карту на антенну и повторите.")
                self.pending_cmd = None
                return

            # если пришло что-то ещё — просто выйдем
            return


        # if ls.startswith("ERR"):
        #     self._log_error(ls); return
        # иначе — молчим, чтобы не превращать лог в «монитор»

    def _on_serial_error(self, err):
        if err == QSerialPort.SerialPortError.NoError: return
        self._log_error(f"Ошибка порта: {err}")
        if self.ser.isOpen(): self.ser.close()

    # ---------- Человекочитаемый лог ----------
    def _log_info(self, text: str): self.log.append(f"• {text}")
    def _log_ok(self, text: str):   self.log.append(f"✓ {text}")
    def _log_error(self, text: str):self.log.append(f"✗ {text}")

    # ---------- Файл / Справка ----------
    def do_open(self):
        path, _ = QFileDialog.getOpenFileName(self, "Открыть файл", "", "Text (*.txt);;All (*)")
        if not path: return
        try:
            with open(path, "r", encoding="utf-8") as f: data = f.read()
            self._log_info(f"Открыт файл: {path}")
            self.log.append(data)
        except Exception as e:
            self._log_error(f"Ошибка чтения: {e}")

    def do_save(self):
        path, _ = QFileDialog.getSaveFileName(self, "Сохранить", "", "Text (*.txt)")
        if not path: return
        try:
            with open(path, "w", encoding="utf-8") as f: f.write(self.log.toPlainText())
            self._log_ok(f"Сохранено: {path}")
        except Exception as e:
            self._log_error(f"Ошибка сохранения: {e}")

    def show_help(self):
        text = (
            "Команды прошивки:\n"
            "  I  - Identify (UID/SAK/Type + soft magic-check)\n"
            "  D  - Diagnostic (UID/UID size/ATQA/SAK/Type + magic-check)\n"
            "  M  - Magic test (multi-variant backdoor check)\n"
            "  M2 - Magic test Gen2 (safe WRITE same Block0)\n"
            "  R  - Read full dump (0..15) with C-bits\n"
            "  R2 - Read full dump + semantic permissions\n"
            "  P  - Print permissions (C-bits) for all sectors\n"
            "  P2 - Print semantic permissions for all sectors\n"
            "  RB <blk>  - Read block (0..63)\n"
            "  RS <sec>  - Read sector (0..15)\n"
            "  KS   - Show key slots\n"
            "  KF i HEX12 - Fill slot i with 12 hex\n"
            "  KCLR - Reset key slots to defaults\n"
            "  WB <blk> <32HEX> - Write data block if allowed by C-bits\n"
            "  KLOAD COMMON - Load common keys to slots\n"
            "  KSCAN - Try all sectors and report working slots (A/B)\n"
            "  WT <sec> <KA|-> <AB|-> <GP|-> <KB|->  - Write sector trailer (safe)\n"
            "  WUID <8hex> [KEEP|MANUF <22hex>|ZERO] - Write UID, BCC auto\n"
            "  RECOVER  - Reset RF & reselect card (fixes NoCard after ops)\n"
        )
        QMessageBox.information(self, "Хелп (команды)", text)

    def show_about(self):
        QMessageBox.information(self, "О программе",
            f"{APP_AUTHOR}\nВерсия {APP_VER}\nGUI для Arduino + RC522/MIFARE Classic")

def main():
    app = QApplication(sys.argv)
    QSettings.setDefaultFormat(QSettings.Format.IniFormat)
    app.setOrganizationName(APP_ORG)
    app.setApplicationName(APP_NAME)
    w = MainWindow(); w.show()
    sys.exit(app.exec())

if __name__ == "__main__":
    main()
