"""Chain Captain OTP serial tool.

Talks to the ESP-IDF firmware console on the device's native USB port (COM*).
It manages a list of TOTP tokens on the device:
  * add a token from a Base32 secret or a whole otpauth://totp/... URI
  * delete a token, or make one the active token (the device also cycles with B/C)
  * push the PC's UTC time to the device RTC
  * show the active code and cross-check it against a local computation

Protocol (firmware side, see main/otp/otp_console.cpp):
  ->  OTP PING | STATUS | CODE | LIST | TIME <epoch>
      | ADD <base32> [issuer=..] [account=..] [digits=..] [period=..] [algo=..]
      | KEY <base32> ... (replace the whole list with one token)
      | DEL <index> | SELECT <index> | CLEAR | SHOW
  <-  #OTP OK ...   /   #OTP ERR ...
  LIST answers with two lines: "OK LIST count=.. sel=.." then
  "OK ITEMS items=0:issuer|account|6|30|sha1;1:..." (percent-encoded names).

Run:  python otp_tool.py [--port COM4]
"""
from __future__ import annotations

import argparse
import base64
import hashlib
import hmac
import re
import struct
import sys
import time
from dataclasses import dataclass, field
from queue import Empty, Queue
from typing import Optional
from urllib.parse import parse_qs, quote, unquote, urlparse

try:
    import serial
    from serial.tools import list_ports
except ImportError:  # pragma: no cover - guidance for a missing dependency
    print("pyserial is required:  python -m pip install pyserial", file=sys.stderr)
    raise

from PySide6.QtCore import QThread, Qt, QTimer, Signal
from PySide6.QtGui import QFont, QTextCursor
from PySide6.QtWidgets import (
    QApplication,
    QComboBox,
    QGridLayout,
    QGroupBox,
    QHBoxLayout,
    QLabel,
    QLineEdit,
    QListWidget,
    QPlainTextEdit,
    QProgressBar,
    QPushButton,
    QVBoxLayout,
    QWidget,
)

PROTOCOL_PREFIXES = ("#OTP ", "#PWD ", "#BLE ")
STATUS_POLL_MS = 1000
ALGORITHM_NAMES = {"SHA1": "sha1", "SHA256": "sha256"}


# ----------------------------------------------------------------------------- totp


def decode_base32(text: str) -> Optional[bytes]:
    cleaned = "".join(ch for ch in text.upper() if ch not in " -\t\r\n")
    if not cleaned:
        return None
    cleaned += "=" * ((8 - len(cleaned) % 8) % 8)
    try:
        secret = base64.b32decode(cleaned)
    except Exception:
        return None
    return secret or None


def totp(secret: bytes, epoch: int, period: int = 30, digits: int = 6, algorithm: str = "sha1") -> str:
    counter = struct.pack(">Q", max(0, epoch) // period)
    digest = hmac.new(secret, counter, algorithm).digest()
    offset = digest[-1] & 0x0F
    value = struct.unpack(">I", digest[offset : offset + 4])[0] & 0x7FFFFFFF
    return str(value % (10**digits)).zfill(digits)


def parse_otpauth(text: str) -> dict:
    """Parse an otpauth://totp/... URI. Raises ValueError with a readable reason."""
    parsed = urlparse(text.strip())
    if parsed.scheme.lower() != "otpauth":
        raise ValueError("不是 otpauth:// URI")

    kind = parsed.netloc.lower()
    if kind != "totp":
        raise ValueError(f"只支持 otpauth://totp；{kind} 是计数器型，设备不支持")

    params = {key.lower(): value[0] for key, value in parse_qs(parsed.query).items()}
    secret = params.get("secret", "").strip()
    if not secret:
        raise ValueError("URI 缺少 secret 参数")
    if decode_base32(secret) is None:
        raise ValueError("secret 不是合法的 Base32")

    label = unquote(parsed.path.lstrip("/"))
    issuer = params.get("issuer") or ""
    account = label
    if ":" in label:
        prefix, _, rest = label.partition(":")
        issuer = issuer or prefix
        account = rest

    try:
        digits = int(params.get("digits", 6))
        period = int(params.get("period", 30))
    except ValueError as error:
        raise ValueError(f"digits/period 不是整数: {error}") from error
    algorithm = params.get("algorithm", "SHA1").upper()

    if algorithm not in ALGORITHM_NAMES:
        raise ValueError(f"不支持的算法 {algorithm}（只支持 SHA1 / SHA256）")
    if not 6 <= digits <= 8:
        raise ValueError(f"不支持的位数 {digits}（设备支持 6..8）")
    if not 15 <= period <= 300:
        raise ValueError(f"不支持的周期 {period}s（设备支持 15..300）")

    return {
        "secret": secret,
        "digits": digits,
        "period": period,
        "algorithm": algorithm,
        "issuer": issuer.strip(),
        "account": account.strip(),
    }


def describe_otpauth(info: dict) -> str:
    who = " / ".join(part for part in (info["issuer"], info["account"]) if part) or "未命名"
    return f"{who} · {info['digits']} 位 / {info['period']}s / {info['algorithm']}"


def token_key(issuer: str, account: str, digits: int, period: int, algorithm: str) -> str:
    """Identity used to remember which secrets this session pushed to the device."""
    return f"{issuer}|{account}|{digits}|{period}|{algorithm}"


# --------------------------------------------------------------------------- serial


class SerialThread(QThread):
    """Owns the serial port; the UI only pushes strings and listens to signals."""

    protocol_line = Signal(str)
    other_line = Signal(str)
    connection_changed = Signal(bool, str)

    def __init__(self, port: str, parent: Optional[QWidget] = None) -> None:
        super().__init__(parent)
        self._port = port
        self._outbox: "Queue[str]" = Queue()
        self._stop = False

    def send(self, text: str) -> None:
        self._outbox.put(text)

    def stop(self) -> None:
        self._stop = True
        self.wait(2000)

    def run(self) -> None:
        try:
            port = serial.Serial(self._port, 115200, timeout=0.02, write_timeout=2)
        except Exception as error:  # noqa: BLE001 - reported to the UI
            self.connection_changed.emit(False, f"打开失败: {error}")
            return

        try:
            time.sleep(0.2)
            port.reset_input_buffer()
            self.connection_changed.emit(True, f"已连接 {self._port}")
            buffer = ""
            while not self._stop:
                try:
                    while True:
                        command = self._outbox.get_nowait()
                        port.write((command + "\r\n").encode("utf-8"))
                        port.flush()
                except Empty:
                    pass

                try:
                    chunk = port.read(4096)
                except Exception as error:  # noqa: BLE001
                    self.connection_changed.emit(False, f"读取失败: {error}")
                    break
                if not chunk:
                    continue

                buffer += chunk.decode("utf-8", "replace")
                while "\n" in buffer:
                    line, buffer = buffer.split("\n", 1)
                    line = line.rstrip("\r")
                    if not line:
                        continue
                    if line.startswith(PROTOCOL_PREFIXES):
                        # Keep the prefix: the UI dispatches on it (#OTP / #PWD / #BLE).
                        self.protocol_line.emit(line)
                    else:
                        self.other_line.emit(line)
        finally:
            port.close()
            self.connection_changed.emit(False, "已断开")


# ----------------------------------------------------------------------------- UI


@dataclass
class DeviceState:
    key_set: bool = False
    time_synced: bool = False
    rtc_valid: bool = False
    count: int = 0
    index: int = 0
    issuer: str = ""
    account: str = ""
    digits: int = 6
    period: int = 30
    algorithm: str = "sha1"
    epoch: int = -1
    code: str = ""
    remaining: int = 0
    clock: str = ""
    secret_bytes: int = 0


@dataclass
class TokenRow:
    issuer: str = ""
    account: str = ""
    digits: int = 6
    period: int = 30
    algorithm: str = "sha1"

    def label(self) -> str:
        who = " / ".join(part for part in (self.issuer, self.account) if part) or "（未命名）"
        return f"{who}   {self.digits}位/{self.period}s/{self.algorithm}"


@dataclass
class PasswordRow:
    index: int = 0
    name: str = ""
    username: str = ""
    login_mode: bool = True


class OtpTool(QWidget):
    def __init__(self, initial_port: Optional[str]) -> None:
        super().__init__()
        self.setWindowTitle("Chain Captain · OTP 串口工具")
        self.resize(860, 820)

        self._thread: Optional[SerialThread] = None
        self._state = DeviceState()
        self._state_at = 0.0
        self._tokens: list[TokenRow] = []
        self._passwords: list[PasswordRow] = []
        self._pwd_selected = 0
        self._pwd_count = 0
        self._known: dict[str, bytes] = {}

        self._status_poll = QTimer(self)
        self._status_poll.setInterval(STATUS_POLL_MS)
        self._status_poll.timeout.connect(self._request_status)
        self._tick = QTimer(self)
        self._tick.setInterval(200)
        self._tick.timeout.connect(self._refresh_code)
        self._tick.start()

        self._build_ui(initial_port)
        self._refresh_ports()
        self._update_status_labels()

    # ------------------------------------------------------------------ layout

    def _build_ui(self, initial_port: Optional[str]) -> None:
        root = QVBoxLayout(self)

        connection = QHBoxLayout()
        connection.addWidget(QLabel("串口"))
        self.port_combo = QComboBox()
        self.port_combo.setMinimumWidth(160)
        connection.addWidget(self.port_combo)
        self.refresh_button = QPushButton("刷新")
        self.refresh_button.clicked.connect(self._refresh_ports)
        connection.addWidget(self.refresh_button)
        self.connect_button = QPushButton("连接")
        self.connect_button.clicked.connect(self._toggle_connection)
        connection.addWidget(self.connect_button)
        self.connection_label = QLabel("未连接")
        connection.addWidget(self.connection_label, 1)
        root.addLayout(connection)

        if initial_port:
            index = self.port_combo.findText(initial_port)
            if index >= 0:
                self.port_combo.setCurrentIndex(index)

        # Clock
        clock_box = QGroupBox("时间（TOTP 对时间敏感，先对时）")
        clock_layout = QGridLayout(clock_box)
        self.clock_label = QLabel("-")
        self.clock_label.setFont(QFont("Consolas", 13, QFont.Weight.Bold))
        clock_layout.addWidget(QLabel("设备时间"), 0, 0)
        clock_layout.addWidget(self.clock_label, 0, 1, 1, 4)
        self.sync_button = QPushButton("同步电脑时间 (UTC)")
        self.sync_button.clicked.connect(self._sync_time)
        clock_layout.addWidget(self.sync_button, 1, 0, 1, 2)
        clock_layout.addWidget(QLabel("手动 epoch"), 1, 2)
        self.epoch_input = QLineEdit()
        self.epoch_input.setPlaceholderText("如 1700000010")
        clock_layout.addWidget(self.epoch_input, 1, 3)
        self.epoch_button = QPushButton("写入")
        self.epoch_button.clicked.connect(self._apply_manual_epoch)
        clock_layout.addWidget(self.epoch_button, 1, 4)
        root.addWidget(clock_box)

        # Tokens
        token_box = QGroupBox("账号（设备最多 8 个，屏幕上按 B/C 切换）")
        token_layout = QGridLayout(token_box)

        self.secret_input = QLineEdit()
        self.secret_input.setPlaceholderText("Base32 密钥，或整条 otpauth://totp/... URI")
        token_layout.addWidget(self.secret_input, 0, 0, 1, 4)

        self.add_button = QPushButton("添加账号")
        self.add_button.clicked.connect(self._add_token)
        token_layout.addWidget(self.add_button, 0, 4)

        self.parsed_label = QLabel("")
        self.parsed_label.setStyleSheet("color: #6a9955;")
        token_layout.addWidget(self.parsed_label, 1, 0, 1, 5)

        self.token_list = QListWidget()
        self.token_list.setFixedHeight(96)
        token_layout.addWidget(self.token_list, 2, 0, 1, 3)

        side = QVBoxLayout()
        self.select_button = QPushButton("设为当前")
        self.select_button.clicked.connect(self._select_token)
        side.addWidget(self.select_button)
        self.delete_button = QPushButton("删除")
        self.delete_button.clicked.connect(self._delete_token)
        side.addWidget(self.delete_button)
        self.show_button = QPushButton("在设备上显示")
        self.show_button.clicked.connect(lambda: self._send("OTP SHOW"))
        side.addWidget(self.show_button)
        self.otp_type_button = QPushButton("在电脑上输入口令")
        self.otp_type_button.clicked.connect(lambda: self._send("OTP TYPE"))
        side.addWidget(self.otp_type_button)
        side.addStretch(1)
        token_layout.addLayout(side, 2, 3, 1, 2)

        self.secret_state_label = QLabel("-")
        token_layout.addWidget(self.secret_state_label, 3, 0, 1, 5)
        root.addWidget(token_box)

        # Passwords (typed over Bluetooth HID)
        pwd_box = QGroupBox("密码（通过蓝牙键盘输入到电脑）")
        pwd_layout = QGridLayout(pwd_box)

        self.pwd_name = QLineEdit()
        self.pwd_name.setPlaceholderText("名称，如 GitHub")
        pwd_layout.addWidget(self.pwd_name, 0, 0)
        self.pwd_user = QLineEdit()
        self.pwd_user.setPlaceholderText("用户名")
        pwd_layout.addWidget(self.pwd_user, 0, 1)
        self.pwd_secret = QLineEdit()
        self.pwd_secret.setPlaceholderText("密码")
        self.pwd_secret.setEchoMode(QLineEdit.EchoMode.Password)
        pwd_layout.addWidget(self.pwd_secret, 0, 2)
        self.pwd_mode = QComboBox()
        self.pwd_mode.addItems(["登录表单（用户名+Tab+密码+回车）", "仅密码"])
        pwd_layout.addWidget(self.pwd_mode, 0, 3)
        self.pwd_add_button = QPushButton("添加条目")
        self.pwd_add_button.clicked.connect(self._add_password)
        pwd_layout.addWidget(self.pwd_add_button, 0, 4)

        self.pwd_list = QListWidget()
        self.pwd_list.setFixedHeight(96)
        pwd_layout.addWidget(self.pwd_list, 1, 0, 1, 3)

        pwd_side = QVBoxLayout()
        self.pwd_select_button = QPushButton("设为当前")
        self.pwd_select_button.clicked.connect(self._select_password)
        pwd_side.addWidget(self.pwd_select_button)
        self.pwd_type_button = QPushButton("在电脑上输入")
        self.pwd_type_button.clicked.connect(self._type_password)
        pwd_side.addWidget(self.pwd_type_button)
        self.pwd_delete_button = QPushButton("删除")
        self.pwd_delete_button.clicked.connect(self._delete_password)
        pwd_side.addWidget(self.pwd_delete_button)
        pwd_side.addStretch(1)
        pwd_layout.addLayout(pwd_side, 1, 3, 1, 2)

        self.ble_label = QLabel("蓝牙：未知")
        pwd_layout.addWidget(self.ble_label, 2, 0, 1, 3)

        ble_buttons = QHBoxLayout()
        self.ble_clear_button = QPushButton("解除配对")
        self.ble_clear_button.clicked.connect(self._clear_ble_bonds)
        ble_buttons.addWidget(self.ble_clear_button)
        self.ble_toggle_button = QPushButton("开始/停止广播")
        self.ble_toggle_button.clicked.connect(self._toggle_ble_advertising)
        ble_buttons.addWidget(self.ble_toggle_button)
        pwd_layout.addLayout(ble_buttons, 2, 3, 1, 2)
        root.addWidget(pwd_box)

        # Live code
        code_box = QGroupBox("当前口令")
        code_layout = QVBoxLayout(code_box)
        self.code_label = QLabel("------")
        self.code_label.setAlignment(Qt.AlignmentFlag.AlignCenter)
        self.code_label.setFont(QFont("Consolas", 42, QFont.Weight.Bold))
        code_layout.addWidget(self.code_label)
        self.progress = QProgressBar()
        self.progress.setRange(0, 30)
        self.progress.setTextVisible(False)
        self.progress.setFixedHeight(10)
        code_layout.addWidget(self.progress)
        self.local_label = QLabel("本地校验：-")
        self.local_label.setAlignment(Qt.AlignmentFlag.AlignCenter)
        code_layout.addWidget(self.local_label)
        root.addWidget(code_box)

        # Log
        log_box = QGroupBox("通讯日志")
        log_layout = QVBoxLayout(log_box)
        self.log_view = QPlainTextEdit()
        self.log_view.setReadOnly(True)
        self.log_view.setMaximumBlockCount(2000)
        self.log_view.setFont(QFont("Consolas", 9))
        log_layout.addWidget(self.log_view)
        root.addWidget(log_box, 1)

        # Connected last: the handler touches widgets created above.
        self.secret_input.textChanged.connect(self._on_secret_text_changed)

    # ------------------------------------------------------------------ actions

    def _refresh_ports(self) -> None:
        current = self.port_combo.currentText()
        self.port_combo.clear()
        ports = sorted(port.device for port in list_ports.comports())
        self.port_combo.addItems(ports)
        if current and current in ports:
            self.port_combo.setCurrentText(current)
        elif ports:
            preferred = next((p for p in ports if p == "COM4"), ports[0])
            self.port_combo.setCurrentText(preferred)

    def _toggle_connection(self) -> None:
        if self._thread is not None:
            self._disconnect()
            return

        port = self.port_combo.currentText().strip()
        if not port:
            self._log("没有可用串口")
            return

        self._thread = SerialThread(port, self)
        self._thread.protocol_line.connect(self._on_protocol)
        self._thread.other_line.connect(lambda line: self._log(line, dim=True))
        self._thread.connection_changed.connect(self._on_connection_changed)
        self._thread.start()
        self.connect_button.setText("断开")

    def _disconnect(self) -> None:
        self._status_poll.stop()
        if self._thread is not None:
            self._thread.stop()
            self._thread.deleteLater()
            self._thread = None
        self.connect_button.setText("连接")

    def _on_connection_changed(self, connected: bool, message: str) -> None:
        self.connection_label.setText(message)
        if connected:
            self._status_poll.start()
            self._send("OTP PING")
            self._request_status()
            self._request_tokens()
            self._request_passwords()
        else:
            self._status_poll.stop()
            self._state = DeviceState()
            self._tokens.clear()
            self.token_list.clear()
            self._update_status_labels()
            self.connect_button.setText("连接")
            if self._thread is not None:
                self._thread.wait(500)

    def _send(self, command: str) -> None:
        if self._thread is None:
            self._log("未连接，命令未发送")
            return
        self._log(f"> {command}", outgoing=True)
        self._thread.send(command)

    def _request_status(self) -> None:
        self._send("OTP STATUS")

    def _request_tokens(self) -> None:
        self._send("OTP LIST")

    def _request_passwords(self) -> None:
        self._send("PWD LIST")
        self._send("BLE STATUS")

    def _add_password(self) -> None:
        name = self.pwd_name.text().strip()
        password = self.pwd_secret.text()
        if not name or not password:
            self._log("密码条目需要名称和密码")
            return
        mode = "login" if self.pwd_mode.currentIndex() == 0 else "pass"
        command = (
            f"PWD ADD name={quote(name, safe='')} "
            f"user={quote(self.pwd_user.text().strip(), safe='')} "
            f"pass={quote(password, safe='')} mode={mode}"
        )
        self._send(command)
        self.pwd_name.clear()
        self.pwd_user.clear()
        self.pwd_secret.clear()

    def _current_password_row(self) -> Optional[int]:
        index = self.pwd_list.currentRow()
        return index if 0 <= index < len(self._passwords) else None

    def _delete_password(self) -> None:
        row = self._current_password_row()
        if row is None:
            self._log("先在列表里选一个密码条目")
            return
        self._send(f"PWD DEL {row}")

    def _select_password(self) -> None:
        row = self._current_password_row()
        if row is None:
            self._log("先在列表里选一个密码条目")
            return
        self._send(f"PWD SELECT {row}")

    def _type_password(self) -> None:
        row = self._current_password_row()
        if row is None:
            self._log("先在列表里选一个密码条目")
            return
        self._send(f"PWD TYPE {row}")

    def _sync_time(self) -> None:
        self._send(f"OTP TIME {int(time.time())}")

    def _apply_manual_epoch(self) -> None:
        text = self.epoch_input.text().strip()
        if not text.lstrip("-").isdigit():
            self._log("epoch 必须是整数")
            return
        self._send(f"OTP TIME {int(text)}")

    def _local_secret(self) -> Optional[bytes]:
        """Secret of the active token, if this session knows it."""
        state = self._state
        key = token_key(state.issuer, state.account, state.digits, state.period, state.algorithm)
        return self._known.get(key)

    def _on_secret_text_changed(self, text: str) -> None:
        text = text.strip()
        if not text:
            self.parsed_label.setText("")
            return

        if text.lower().startswith("otpauth://"):
            try:
                info = parse_otpauth(text)
            except ValueError as error:
                self.parsed_label.setText(f"⚠ {error}")
            else:
                self.parsed_label.setText("识别为 otpauth：" + describe_otpauth(info))
        elif decode_base32(text) is not None:
            self.parsed_label.setText("裸 Base32（6 位 / 30s / SHA1，可命名的请用 otpauth URI）")
        else:
            self.parsed_label.setText("⚠ 不是合法的 Base32")

    def _add_token(self) -> None:
        text = self.secret_input.text().strip()
        if not text:
            self._log("先填入 Base32 密钥或 otpauth:// URI")
            return

        if text.lower().startswith("otpauth://"):
            try:
                info = parse_otpauth(text)
            except ValueError as error:
                self._log(f"URI 解析失败：{error}")
                return
            issuer, account = info["issuer"], info["account"]
            command = (
                f"OTP ADD {info['secret']} "
                f"issuer={quote(issuer, safe='')} account={quote(account, safe='')} "
                f"digits={info['digits']} period={info['period']} algo={info['algorithm'].lower()}"
            )
            digits, period = info["digits"], info["period"]
            algorithm = info["algorithm"].lower()
            secret = decode_base32(info["secret"])
            self._log(f"导入 {describe_otpauth(info)}")
        else:
            secret = decode_base32(text)
            if secret is None:
                self._log("本地校验失败：不是合法的 Base32")
                return
            issuer, account, digits, period, algorithm = "", "", 6, 30, "sha1"
            command = f"OTP ADD {text}"
            self._log("导入裸 Base32（未命名）")

        if secret is not None:
            self._known[token_key(issuer, account, digits, period, algorithm)] = secret
        self._send(command)
        self.secret_input.clear()

    def _current_row(self) -> Optional[int]:
        index = self.token_list.currentRow()
        return index if 0 <= index < len(self._tokens) else None

    def _delete_token(self) -> None:
        row = self._current_row()
        if row is None:
            self._log("先在列表里选一个账号")
            return
        self._send(f"OTP DEL {row}")

    def _select_token(self) -> None:
        row = self._current_row()
        if row is None:
            self._log("先在列表里选一个账号")
            return
        self._send(f"OTP SELECT {row}")

    # ---------------------------------------------------------------- responses

    def _on_protocol(self, line: str) -> None:
        self._log(f"< {line}")
        prefix, _, body = line.partition(" ")
        if prefix == "#PWD":
            self._handle_pwd(body)
        elif prefix == "#BLE":
            self._handle_ble(body)
        else:
            self._handle_otp(body)

    def _handle_ble(self, body: str) -> None:
        if body.startswith("OK STATUS"):
            fields = self._fields(body)
            if fields.get("connected") == "1":
                text = "蓝牙：已连接"
            elif fields.get("adv") == "1":
                text = "蓝牙：广播中，等待配对（系统蓝牙里选 Chain Captain）"
            else:
                text = "蓝牙：未广播（点开始/停止广播）"
            if "bonds" in fields:
                text += f" · 已绑定 {fields['bonds']} 台"
            self.ble_label.setText(text)
            self._ble_advertising = fields.get("adv") == "1"
        elif body.startswith(("OK CLEAR", "OK STOP", "OK START")):
            self._send("BLE STATUS")

    def _clear_ble_bonds(self) -> None:
        self._send("BLE CLEAR")

    def _toggle_ble_advertising(self) -> None:
        self._send("BLE STOP" if getattr(self, "_ble_advertising", False) else "BLE START")

    def _handle_pwd(self, body: str) -> None:
        if body.startswith("OK LIST"):
            fields = self._fields(body)
            self._pwd_selected = int(fields.get("sel", 0))
            self._pwd_count = int(fields.get("count", 0))
            if self._pwd_count == 0:
                self.pwd_list.clear()
        elif body.startswith("OK ITEMS"):
            match = re.search(r"items=(\S*)", body)
            if not match:
                return
            rows: list[PasswordRow] = []
            for chunk in match.group(1).split(";"):
                if not chunk:
                    continue
                index_part, _, rest = chunk.partition(":")
                parts = rest.split("|")
                if len(parts) != 3:
                    continue
                rows.append(
                    PasswordRow(
                        index=int(index_part),
                        name=unquote(parts[0]),
                        username=unquote(parts[1]),
                        login_mode=parts[2] == "login",
                    )
                )
            self._passwords = rows
            self.pwd_list.clear()
            for row in rows:
                mode = "登录表单" if row.login_mode else "仅密码"
                self.pwd_list.addItem(f"{row.index}. {row.name}   {row.username or '-'}   {mode}")
            if 0 <= self._pwd_selected < self.pwd_list.count():
                self.pwd_list.setCurrentRow(self._pwd_selected)
        elif body.startswith(("OK ADD", "OK DEL", "OK SELECT", "OK CLEAR")):
            self._request_passwords()

    def _handle_otp(self, body: str) -> None:
        if body.startswith("OK STATUS"):
            self._parse_status(body)
        elif body.startswith("OK LIST"):
            self._expect_items = True
        elif body.startswith("OK ITEMS"):
            self._parse_items(body)
        elif body.startswith("OK CODE"):
            self._parse_code(body)
        elif body.startswith("OK TIME"):
            self._state_at = time.time()
            self._request_status()
        elif body.startswith(("OK ADD", "OK DEL", "OK SELECT", "OK CLEAR", "OK KEY")):
            self._request_tokens()
            self._request_status()

    @staticmethod
    def _fields(line: str) -> dict[str, str]:
        return dict(re.findall(r"(\w+)=(\S+)", line))

    def _parse_status(self, line: str) -> None:
        fields = self._fields(line)
        state = DeviceState()
        state.key_set = fields.get("key") == "1"
        state.time_synced = fields.get("tset") == "1"
        state.rtc_valid = fields.get("rtc") == "1"
        state.count = int(fields.get("count", 0))
        state.index = int(fields.get("index", 0))
        state.issuer = unquote(fields.get("issuer", ""))
        state.account = unquote(fields.get("account", ""))
        state.digits = int(fields.get("digits", 6))
        state.period = int(fields.get("period", 30))
        state.algorithm = fields.get("algo", "sha1").lower()
        state.epoch = int(fields.get("epoch", -1))
        state.remaining = int(fields.get("remain", 0))
        state.secret_bytes = int(fields.get("secret_bytes", 0))
        code = fields.get("code", "-")
        state.code = "" if code == "-" else code
        state.clock = fields.get("clock", "")
        self._state = state
        self._state_at = time.time()
        self._update_status_labels()

    def _parse_items(self, line: str) -> None:
        match = re.search(r"items=(\S*)", line)
        if not match:
            return

        rows: list[TokenRow] = []
        for chunk in match.group(1).split(";"):
            if not chunk:
                continue
            fields = chunk.split(":")
            if len(fields) != 2:
                continue
            parts = fields[1].split("|")
            if len(parts) != 5:
                continue
            rows.append(
                TokenRow(
                    issuer=unquote(parts[0]),
                    account=unquote(parts[1]),
                    digits=int(parts[2]),
                    period=int(parts[3]),
                    algorithm=parts[4].lower(),
                )
            )

        self._tokens = rows
        self.token_list.clear()
        for row in rows:
            self.token_list.addItem(row.label())
        self._highlight_active()

    def _parse_code(self, line: str) -> None:
        fields = self._fields(line)
        self._state.code = fields.get("code", "")
        if "remain" in fields:
            self._state.remaining = int(fields["remain"])
        if "epoch" in fields:
            self._state.epoch = int(fields["epoch"])
        self._state_at = time.time()

    # ------------------------------------------------------------------ display

    def _highlight_active(self) -> None:
        index = self._state.index
        if 0 <= index < self.token_list.count():
            self.token_list.setCurrentRow(index)

    def _update_status_labels(self) -> None:
        state = self._state

        if state.clock:
            self.clock_label.setText(state.clock.replace("T", "  ") + f"   (epoch {state.epoch})")
        else:
            self.clock_label.setText("-")

        if state.key_set:
            who = " / ".join(part for part in (state.issuer, state.account) if part) or "未命名"
            self.secret_state_label.setText(
                f"当前：{who}   第 {state.index + 1} / {state.count} 个"
                f"   {state.digits}位/{state.period}s/{state.algorithm}"
            )
        else:
            self.secret_state_label.setText("设备未存密钥（添加一个账号）")

        if not state.time_synced or not state.rtc_valid:
            self.secret_state_label.setText(
                self.secret_state_label.text() + "   ⚠ 设备时间未同步，口令会算错"
            )

        self.progress.setRange(0, state.period or 30)
        self._highlight_active()

    def _refresh_code(self) -> None:
        state = self._state
        if not state.key_set or state.epoch < 0:
            self.code_label.setText("------")
            self.progress.setValue(0)
            self.local_label.setText("本地校验：-")
            return

        elapsed = time.time() - self._state_at if self._state_at else 0.0
        epoch_now = state.epoch + int(elapsed)
        period = state.period or 30
        remaining = period - (epoch_now % period)
        self.progress.setRange(0, period)
        self.progress.setValue(remaining)

        code = state.code or "------"
        if len(code) == 6:
            self.code_label.setText(f"{code[:3]} {code[3:]}")
        elif len(code) == 8:
            self.code_label.setText(f"{code[:4]} {code[4:]}")
        else:
            self.code_label.setText(code)

        secret = self._local_secret()
        if secret is None:
            self.local_label.setText("本地校验：本次会话没有这个账号的密钥副本")
        else:
            local = totp(secret, epoch_now, period, state.digits or 6, state.algorithm or "sha1")
            match = "✓ 一致" if local == state.code else "✗ 不一致"
            self.local_label.setText(f"本地校验：{local}  {match}")

    def _log(self, text: str, dim: bool = False, outgoing: bool = False) -> None:
        prefix = "" if dim else ("→ " if outgoing else "← ")
        self.log_view.appendPlainText(f"{prefix}{text}")
        self.log_view.moveCursor(QTextCursor.MoveOperation.End)

    def closeEvent(self, event) -> None:  # noqa: N802 - Qt naming
        self._disconnect()
        super().closeEvent(event)

    _expect_items = False


def main() -> int:
    parser = argparse.ArgumentParser(description="Chain Captain OTP serial tool")
    parser.add_argument("--port", help="串口名，例如 COM4")
    arguments = parser.parse_args()

    app = QApplication(sys.argv)
    window = OtpTool(arguments.port)
    window.show()
    if arguments.port:
        # Launched with an explicit port: connect right away so the window is usable.
        QTimer.singleShot(300, window._toggle_connection)
    return app.exec()


if __name__ == "__main__":
    raise SystemExit(main())
