"""Графическая проверка порта Arduino на Ubuntu. Данные на плату не отправляются."""
import sys

from PyQt6.QtCore import QIODeviceBase, QTimer, Qt
from PyQt6.QtSerialPort import QSerialPort, QSerialPortInfo
from PyQt6.QtWidgets import (
    QApplication, QComboBox, QHBoxLayout, QLabel, QPushButton, QVBoxLayout, QWidget,
)


def port_entries(ports):
    """USB-порты Linux идут первыми; полный путь остаётся значением списка."""
    rows = {}
    for port in ports:
        path = port.systemLocation()
        if not path:
            continue
        details = " / ".join(dict.fromkeys(
            text for text in (port.description(), port.manufacturer()) if text
        ))
        label = f"{path} — {details}" if details else path
        rows[path] = label
    return sorted(rows.items(), key=lambda item: (
        not item[0].startswith(("/dev/ttyACM", "/dev/ttyUSB")), item[0]
    ))


class PortMonitor(QWidget):
    def __init__(self):
        super().__init__()
        self.setWindowTitle("Arduino — проверка порта")
        self.resize(640, 150)
        self.ports = QComboBox()
        self.button = QPushButton("Открыть на чтение")
        self.status = QLabel("Подключи Arduino по USB.")
        self.status.setWordWrap(True)
        self.status.setTextFormat(Qt.TextFormat.PlainText)
        row = QHBoxLayout()
        row.addWidget(self.ports, 1)
        row.addWidget(self.button)
        layout = QVBoxLayout(self)
        layout.addWidget(QLabel("Последовательный порт, 115200 бод"))
        layout.addLayout(row)
        layout.addWidget(self.status)

        self.serial = QSerialPort(self)
        self.serial.readyRead.connect(self.read_serial)
        self.serial.errorOccurred.connect(self.on_error)
        self.connected_path = ""
        self.input_buf = b""
        self.rows = None
        self.button.clicked.connect(self.toggle_port)
        self.timer = QTimer(self)
        self.timer.setInterval(1000)
        self.timer.timeout.connect(self.refresh_ports)
        self.refresh_ports()
        self.timer.start()

    def refresh_ports(self):
        rows = port_entries(QSerialPortInfo.availablePorts())
        if rows == self.rows:
            return
        self.rows = rows
        previous = self.ports.currentData()
        self.ports.clear()
        for path, label in rows:
            self.ports.addItem(label, path)
        index = self.ports.findData(previous)
        if index >= 0:
            self.ports.setCurrentIndex(index)
        self.button.setEnabled(bool(rows) or bool(self.connected_path))
        if not rows and not self.connected_path:
            self.status.setText("Порты не найдены. Проверь USB-кабель и подключение.")
        elif not self.connected_path:
            self.status.setText("Выбери порт Arduino и нажми «Открыть на чтение».")

    def toggle_port(self):
        if self.connected_path:
            self.disconnect("Порт закрыт.")
            return
        path = self.ports.currentData()
        if not path:
            return
        self.input_buf = b""
        self.serial.setPortName(path)
        self.serial.setBaudRate(115200)
        if not self.serial.open(QIODeviceBase.OpenModeFlag.ReadOnly):
            detail = self.serial.errorString()
            if self.serial.error() == QSerialPort.SerialPortError.PermissionError:
                detail += ". Проверь права на порт и закрой другие мониторы Serial."
            self.status.setText(f"Не удалось открыть {path}: {detail}")
            return
        self.connected_path = path
        self.ports.setEnabled(False)
        self.button.setText("Закрыть порт")
        self.status.setText(f"Порт {path} открыт только на чтение. Ждём данные Arduino.")

    def disconnect(self, message):
        self.connected_path = ""
        if self.serial.isOpen():
            self.serial.close()
        self.input_buf = b""
        self.ports.setEnabled(True)
        self.button.setText("Открыть на чтение")
        self.button.setEnabled(bool(self.rows))
        self.status.setText(message)

    def on_error(self, error):
        if self.connected_path and error == QSerialPort.SerialPortError.ResourceError:
            self.disconnect(f"Связь с Arduino потеряна: {self.serial.errorString()}")

    def read_serial(self):
        self.input_buf += bytes(self.serial.readAll())
        lines = self.input_buf.split(b"\n")
        self.input_buf = lines.pop()[-256:]
        for line in lines:
            if line.startswith(b"OK VERSION "):
                version = line[11:].decode("ascii", errors="replace").strip()[:40]
                self.status.setText(f"Arduino на {self.connected_path}: прошивка {version}.")
                return
        if lines and self.status.text().endswith("Ждём данные Arduino."):
            self.status.setText(f"Порт {self.connected_path} открыт, данные поступают.")


def main():
    app = QApplication(sys.argv)
    monitor = PortMonitor()
    monitor.show()
    sys.exit(app.exec())


if __name__ == "__main__":
    main()
