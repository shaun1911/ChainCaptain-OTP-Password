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
import hashlib
import json
import os
import pathlib
import secrets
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

from PySide6.QtCore import QEvent, QThread, Qt, QTimer, Signal
from PySide6.QtGui import QFont, QTextCursor
from PySide6.QtWidgets import (
    QApplication,
    QFrame,
    QComboBox,
    QDialog,
    QDialogButtonBox,
    QMessageBox,
    QHBoxLayout,
    QLabel,
    QLineEdit,
    QListWidget,
    QPlainTextEdit,
    QProgressBar,
    QSizePolicy,
    QPushButton,
    QVBoxLayout,
    QWidget,
)

PROTOCOL_PREFIXES = ("#OTP ", "#PWD ", "#BLE ")
# No polling while nothing changes. Disconnect is detected by the serial thread (a read
# error raises and reports it), and the code/countdown run on the local clock. A slow
# reconcile is kept only to notice changes made *on the device* (buttons, another tool),
# because the firmware never pushes events.
STATUS_POLL_MS = 60000
CODE_REQUEST_MIN_INTERVAL = 2.0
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


APP_DIR = pathlib.Path(os.environ.get("APPDATA", str(pathlib.Path.home()))) / "ChainCaptainTool"
CONFIG_PATH = APP_DIR / "settings.json"
DEFAULT_IDLE_SECONDS = 600
PIN_ITERATIONS = 120_000


def load_config() -> dict:
    try:
        return json.loads(CONFIG_PATH.read_text(encoding="utf-8"))
    except Exception:  # noqa: BLE001 - missing/corrupt config just means "not set up"
        return {}


def save_config(data: dict) -> None:
    APP_DIR.mkdir(parents=True, exist_ok=True)
    CONFIG_PATH.write_text(json.dumps(data, ensure_ascii=False, indent=2), encoding="utf-8")


def hash_pin(pin: str, salt_hex: str) -> str:
    salt = bytes.fromhex(salt_hex)
    return hashlib.pbkdf2_hmac("sha256", pin.encode("utf-8"), salt, PIN_ITERATIONS).hex()


class PinGate(QDialog):
    """Blocks the window until the right PIN is entered (or until it is set up)."""

    def __init__(self, parent, setting_up: bool) -> None:
        super().__init__(parent)
        self.setWindowTitle("设置 PIN" if setting_up else "解锁")
        self.setModal(True)
        self.setMinimumWidth(320)

        layout = QVBoxLayout(self)
        layout.setContentsMargins(20, 18, 20, 16)
        layout.setSpacing(10)

        hint = QLabel(
            "首次使用：设置一个 PIN，之后每次打开工具、或离开超过 %d 分钟都要输入。"
            % (DEFAULT_IDLE_SECONDS // 60)
            if setting_up
            else "输入 PIN 解锁（离开一段时间后会自动重新锁定）"
        )
        hint.setWordWrap(True)
        hint.setObjectName("Muted")
        layout.addWidget(hint)

        self.pin_input = QLineEdit()
        self.pin_input.setEchoMode(QLineEdit.EchoMode.Password)
        self.pin_input.setPlaceholderText("至少 4 位数字")
        self.pin_input.setMaxLength(12)
        layout.addWidget(self.pin_input)

        self.confirm_input = QLineEdit()
        self.confirm_input.setEchoMode(QLineEdit.EchoMode.Password)
        self.confirm_input.setPlaceholderText("再输一次")
        self.confirm_input.setMaxLength(12)
        if setting_up:
            layout.addWidget(self.confirm_input)

        self.error_label = QLabel("")
        self.error_label.setObjectName("Muted")
        layout.addWidget(self.error_label)

        buttons = QDialogButtonBox(QDialogButtonBox.StandardButton.Ok | QDialogButtonBox.StandardButton.Cancel)
        buttons.accepted.connect(self.accept)
        buttons.rejected.connect(self.reject)
        layout.addWidget(buttons)

        self.setStyleSheet(
            "QDialog { background: #151A21; } QLabel { color: #C9D1D9; }"
            "QLineEdit { background:#0F141A; border:1px solid #2A3441; border-radius:8px; padding:8px 10px; }"
            "QPushButton { background:#238636; border:1px solid #2EA043; border-radius:8px;"
            " padding:7px 16px; color:#fff; font-weight:600; }"
        )
        self._setting_up = setting_up

    def pin(self) -> str:
        return self.pin_input.text()


class OtpTool(QWidget):
    def __init__(self, initial_port: Optional[str]) -> None:
        super().__init__()
        self.setWindowTitle("Chain Captain · OTP 串口工具")
        self.resize(1000, 900)
        self.setMinimumSize(940, 820)

        self._thread: Optional[SerialThread] = None
        self._state = DeviceState()
        self._state_at = 0.0
        self._last_code_request = 0.0
        self._config = load_config()
        self._unlocked = False
        self._last_activity = time.time()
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
        self._apply_theme()
        self._refresh_ports()
        self._update_status_labels()

        self._lock_tick = QTimer(self)
        self._lock_tick.setInterval(5000)
        self._lock_tick.timeout.connect(self._check_idle)
        self._lock_tick.start()
        QTimer.singleShot(0, self._prompt_unlock)

    # ------------------------------------------------------------------ layout

    # ---------------------------------------------------------------- theme

    def _apply_theme(self) -> None:
        QApplication.instance().setStyle("Fusion")
        self.setStyleSheet(
            """
            QWidget { background: #0E1116; color: #E6EDF3; font-size: 13px; }
            QFrame#AppBar, QFrame#Card {
                background: #151A21; border: 1px solid #222A35; border-radius: 12px;
            }
            QLabel { background: transparent; }
            QLabel#AppTitle { font-size: 17px; font-weight: 700; color: #F0F6FC; }
            QLabel#CardTitle { font-size: 13px; font-weight: 600; color: #C9D1D9; letter-spacing: 0.4px; }
            QLabel#Muted { color: #8B949E; }
            QLabel#Code {
                font-family: Consolas, "Cascadia Mono", monospace;
                font-size: 40px; font-weight: 700; color: #3FB950; letter-spacing: 6px;
            }
            QLabel#Pill {
                background: #1B222B; color: #8B949E; border-radius: 11px;
                padding: 4px 12px; font-size: 12px;
            }
            QLabel#Pill[state="ok"] { background: #12331F; color: #3FB950; }
            QLabel#Pill[state="warn"] { background: #332701; color: #D29922; }

            QLineEdit, QComboBox, QPlainTextEdit, QListWidget {
                background: #0F141A; border: 1px solid #2A3441; border-radius: 8px;
                padding: 6px 10px; selection-background-color: #1F6F3F;
            }
            QLineEdit:focus, QComboBox:focus, QPlainTextEdit:focus { border: 1px solid #2EA043; }
            QComboBox QAbstractItemView {
                background: #151A21; border: 1px solid #2A3441;
                selection-background-color: #1F6F3F;
            }
            QListWidget { padding: 4px; }
            QListWidget::item { padding: 8px 10px; border-radius: 6px; color: #C9D1D9; }
            QListWidget::item:hover { background: #1B222B; }
            QListWidget::item:selected { background: #17352A; color: #F0F6FC; }

            QPushButton {
                background: #1B222B; border: 1px solid #2A3441; border-radius: 8px;
                padding: 8px 16px; min-height: 20px; color: #C9D1D9; font-weight: 500;
            }
            QPushButton:hover { background: #232C37; border-color: #3A4756; }
            QPushButton:pressed { background: #151A21; }
            QPushButton#Primary {
                background: #238636; border: 1px solid #2EA043; color: #FFFFFF; font-weight: 600;
            }
            QPushButton#Primary:hover { background: #2EA043; }
            QPushButton#Primary:disabled { background: #1B222B; color: #57606A; border-color: #2A3441; }
            QPushButton#Danger { color: #F85149; border-color: #46232A; }
            QPushButton#Danger:hover { background: #2A1719; border-color: #6E2D36; }

            QPlainTextEdit#Log {
                font-family: Consolas, "Cascadia Mono", monospace; font-size: 11px;
                color: #8B949E; background: #0B0F14;
            }
            QProgressBar { background: #1B222B; border: none; border-radius: 3px; height: 6px; }
            QProgressBar::chunk { background: #2EA043; border-radius: 3px; }
            QScrollBar:vertical { background: transparent; width: 10px; margin: 2px; }
            QScrollBar::handle:vertical { background: #2A3441; border-radius: 5px; min-height: 24px; }
            QScrollBar::handle:vertical:hover { background: #3A4756; }
            QScrollBar::add-line, QScrollBar::sub-line { height: 0; }
            """
        )

    @staticmethod
    def _card(title: str, subtitle: str = "") -> tuple:
        card = QFrame()
        card.setObjectName("Card")
        layout = QVBoxLayout(card)
        layout.setContentsMargins(16, 14, 16, 14)
        layout.setSpacing(10)

        head = QHBoxLayout()
        head.setSpacing(8)
        label = QLabel(title)
        label.setObjectName("CardTitle")
        head.addWidget(label)
        if subtitle:
            hint = QLabel(subtitle)
            hint.setObjectName("Muted")
            head.addWidget(hint)
        head.addStretch(1)
        layout.addLayout(head)
        return card, layout, head

    def _build_ui(self, initial_port: Optional[str]) -> None:
        root = QVBoxLayout(self)
        root.setContentsMargins(18, 16, 18, 16)
        root.setSpacing(12)

        # ------------------------------------------------------------ app bar
        bar = QFrame()
        bar.setObjectName("AppBar")
        bar_layout = QHBoxLayout(bar)
        bar_layout.setContentsMargins(18, 14, 18, 14)
        bar_layout.setSpacing(10)

        titles = QVBoxLayout()
        titles.setSpacing(2)
        app_title = QLabel("Chain Captain")
        app_title.setObjectName("AppTitle")
        app_sub = QLabel("OTP 口令 · 密码库 · 蓝牙键盘")
        app_sub.setObjectName("Muted")
        titles.addWidget(app_title)
        titles.addWidget(app_sub)
        bar_layout.addLayout(titles)
        bar_layout.addStretch(1)

        self.connection_label = QLabel("未连接")
        self.connection_label.setObjectName("Pill")
        bar_layout.addWidget(self.connection_label)

        self.port_combo = QComboBox()
        self.port_combo.setMinimumWidth(120)
        bar_layout.addWidget(self.port_combo)

        self.refresh_button = QPushButton("刷新")
        self.refresh_button.clicked.connect(self._refresh_ports)
        bar_layout.addWidget(self.refresh_button)

        self.connect_button = QPushButton("连接")
        self.connect_button.setObjectName("Primary")
        self.connect_button.clicked.connect(self._toggle_connection)
        bar_layout.addWidget(self.connect_button)

        root.addWidget(bar)

        if initial_port:
            index = self.port_combo.findText(initial_port)
            if index >= 0:
                self.port_combo.setCurrentIndex(index)

        # ------------------------------------------------------- code hero
        hero = QFrame()
        hero.setObjectName("Card")
        hero_layout = QVBoxLayout(hero)
        hero_layout.setContentsMargins(20, 14, 20, 12)
        hero_layout.setSpacing(10)

        hero_head = QHBoxLayout()
        self.secret_state_label = QLabel("设备未存密钥（添加一个账号）")
        self.secret_state_label.setObjectName("Muted")
        self.secret_state_label.setWordWrap(False)
        hero_head.addWidget(self.secret_state_label)
        hero_head.addStretch(1)
        self.clock_label = QLabel("-")
        self.clock_label.setObjectName("Muted")
        self.clock_label.setFont(QFont("Consolas", 10))
        hero_head.addWidget(self.clock_label)
        hero_layout.addLayout(hero_head)

        self.code_label = QLabel("------")
        self.code_label.setObjectName("Code")
        self.code_label.setAlignment(Qt.AlignmentFlag.AlignCenter)
        self.code_label.setFont(QFont("Consolas", 46, QFont.Weight.Bold))
        hero_layout.addWidget(self.code_label)

        self.progress = QProgressBar()
        self.progress.setRange(0, 30)
        self.progress.setTextVisible(False)
        self.progress.setFixedHeight(6)
        hero_layout.addWidget(self.progress)

        self.local_label = QLabel("本地校验：-")
        self.local_label.setObjectName("Muted")
        self.local_label.setAlignment(Qt.AlignmentFlag.AlignCenter)
        hero_layout.addWidget(self.local_label)

        hero_actions = QHBoxLayout()
        hero_actions.setSpacing(8)
        self.otp_type_button = QPushButton("在电脑上输入")
        self.otp_type_button.setObjectName("Primary")
        self.otp_type_button.clicked.connect(lambda: self._send("OTP TYPE"))
        hero_actions.addWidget(self.otp_type_button)

        self.show_button = QPushButton("在设备上显示")
        self.show_button.clicked.connect(lambda: self._send("OTP SHOW"))
        hero_actions.addWidget(self.show_button)

        self.sync_button = QPushButton("同步时间")
        self.sync_button.clicked.connect(self._sync_time)
        hero_actions.addWidget(self.sync_button)

        hero_actions.addStretch(1)
        hero_actions.addWidget(QLabel("手动 epoch"))
        self.epoch_input = QLineEdit()
        self.epoch_input.setPlaceholderText("如 1700000010")
        self.epoch_input.setMaximumWidth(140)
        hero_actions.addWidget(self.epoch_input)
        self.epoch_button = QPushButton("写入")
        self.epoch_button.clicked.connect(self._apply_manual_epoch)
        hero_actions.addWidget(self.epoch_button)
        hero_layout.addLayout(hero_actions)

        root.addWidget(hero)

        # ------------------------------------------------- accounts + vault
        columns = QHBoxLayout()
        columns.setSpacing(12)

        token_card, token_layout, token_head = self._card("TOTP 账号", "最多 8 个")
        self.token_count_label = QLabel("0/8")
        self.token_count_label.setObjectName("Muted")
        token_head.addWidget(self.token_count_label)

        self.secret_input = QLineEdit()
        self.secret_input.setPlaceholderText("Base32 密钥，或整条 otpauth://totp/... URI")
        token_layout.addWidget(self.secret_input)

        token_row = QHBoxLayout()
        token_row.setSpacing(8)
        self.add_button = QPushButton("添加账号")
        self.add_button.setObjectName("Primary")
        self.add_button.clicked.connect(self._add_token)
        token_row.addWidget(self.add_button)

        self.select_button = QPushButton("设为当前")
        self.select_button.clicked.connect(self._select_token)
        token_row.addWidget(self.select_button)

        self.delete_button = QPushButton("删除")
        self.delete_button.setObjectName("Danger")
        self.delete_button.clicked.connect(self._delete_token)
        token_row.addWidget(self.delete_button)
        token_row.addStretch(1)
        token_layout.addLayout(token_row)

        self.parsed_label = QLabel("")
        self.parsed_label.setObjectName("Muted")
        self.parsed_label.setWordWrap(True)
        token_layout.addWidget(self.parsed_label)

        self.token_list = QListWidget()
        self.token_list.setMinimumHeight(100)
        token_layout.addWidget(self.token_list, 1)
        columns.addWidget(token_card, 1)

        pwd_card, pwd_layout, _ = self._card("密码库", "通过蓝牙键盘输入")
        pwd_form = QHBoxLayout()
        pwd_form.setSpacing(8)
        self.pwd_name = QLineEdit()
        self.pwd_name.setPlaceholderText("名称")
        pwd_form.addWidget(self.pwd_name)
        self.pwd_user = QLineEdit()
        self.pwd_user.setPlaceholderText("用户名")
        pwd_form.addWidget(self.pwd_user)
        self.pwd_secret = QLineEdit()
        self.pwd_secret.setPlaceholderText("密码")
        self.pwd_secret.setEchoMode(QLineEdit.EchoMode.Password)
        pwd_form.addWidget(self.pwd_secret)
        self.pwd_mode = QComboBox()
        self.pwd_mode.addItems(["登录表单", "仅密码"])
        pwd_form.addWidget(self.pwd_mode)
        self.pwd_add_button = QPushButton("添加")
        self.pwd_add_button.setObjectName("Primary")
        self.pwd_add_button.clicked.connect(self._add_password)
        pwd_form.addWidget(self.pwd_add_button)
        pwd_layout.addLayout(pwd_form)

        self.pwd_list = QListWidget()
        self.pwd_list.setMinimumHeight(100)
        pwd_layout.addWidget(self.pwd_list, 1)

        pwd_row = QHBoxLayout()
        pwd_row.setSpacing(8)
        self.pwd_type_button = QPushButton("在电脑上输入")
        self.pwd_type_button.setObjectName("Primary")
        self.pwd_type_button.clicked.connect(self._type_password)
        pwd_row.addWidget(self.pwd_type_button)
        self.pwd_select_button = QPushButton("设为当前")
        self.pwd_select_button.clicked.connect(self._select_password)
        pwd_row.addWidget(self.pwd_select_button)
        self.pwd_delete_button = QPushButton("删除")
        self.pwd_delete_button.setObjectName("Danger")
        self.pwd_delete_button.clicked.connect(self._delete_password)
        pwd_row.addWidget(self.pwd_delete_button)
        pwd_row.addStretch(1)
        pwd_layout.addLayout(pwd_row)
        columns.addWidget(pwd_card, 1)

        root.addLayout(columns, 1)

        # ------------------------------------------------------- bluetooth
        ble_card, ble_layout, ble_head = self._card("蓝牙连接", "单连接：换电脑要先用配对模式")
        self.ble_label = QLabel("蓝牙：未知")
        self.ble_label.setObjectName("Pill")
        ble_head.addWidget(self.ble_label)
        ble_layout.setContentsMargins(16, 10, 16, 10)

        ble_row = QHBoxLayout()
        ble_row.setSpacing(8)
        ble_row.addStretch(1)
        self.ble_toggle_button = QPushButton("开始 / 停止广播")
        self.ble_toggle_button.clicked.connect(self._toggle_ble_advertising)
        ble_row.addWidget(self.ble_toggle_button)
        self.ble_clear_button = QPushButton("解除配对")
        self.ble_clear_button.setObjectName("Danger")
        self.ble_clear_button.clicked.connect(self._clear_ble_bonds)
        ble_row.addWidget(self.ble_clear_button)
        ble_layout.addLayout(ble_row)
        root.addWidget(ble_card)

        # ------------------------------------------------------------- log
        log_card, log_layout, log_head = self._card("通讯日志")
        self.clear_log_button = QPushButton("清空")
        self.clear_log_button.clicked.connect(lambda: self.log_view.clear())
        log_head.addWidget(self.clear_log_button)

        self.log_view = QPlainTextEdit()
        self.log_view.setObjectName("Log")
        self.log_view.setReadOnly(True)
        self.log_view.setMaximumBlockCount(2000)
        self.log_view.setFont(QFont("Consolas", 9))
        self.log_view.setFixedHeight(88)
        log_layout.addWidget(self.log_view)
        log_card.setSizePolicy(QSizePolicy.Policy.Expanding, QSizePolicy.Policy.Maximum)
        root.addWidget(log_card)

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

    def _set_pill(self, label: QLabel, text: str, state: str) -> None:
        # Colour a status pill through its [state] style property.
        label.setText(text)
        label.setProperty('state', state)
        label.style().unpolish(label)
        label.style().polish(label)

    def _on_connection_changed(self, connected: bool, message: str) -> None:
        self._set_pill(self.connection_label, message, 'ok' if connected else 'warn')
        if connected:
            self._status_poll.start()
            self._send("OTP PING")
            self._request_status()
            self._request_tokens()
            self._request_passwords()
            if self._unlocked:
                self._send("PWD UNLOCK")
                if self._config.get("pin_set", True):
                    pass  # PIN already synced at unlock time; nothing to redo here
        else:
            self._status_poll.stop()
            self._state = DeviceState()
            self._tokens.clear()
            self.token_list.clear()
            self.token_count_label.setText("0/8")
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

    def _request_code(self) -> None:
        now = time.time()
        if now - self._last_code_request < CODE_REQUEST_MIN_INTERVAL:
            return
        self._last_code_request = now
        self._send("OTP CODE")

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
            self._set_pill(
                self.ble_label,
                text,
                'ok' if fields.get('connected') == '1' else ('warn' if fields.get('adv') == '1' else ''),
            )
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
        self.token_count_label.setText(f"{len(rows)}/8")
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
                f"当前：{who} · {state.index + 1}/{state.count} · "
                f"{state.digits}位/{state.period}s/{state.algorithm}"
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

        secret = self._local_secret()
        digits = state.digits or 6

        if secret is not None:
            # We hold the secret: compute every frame, so the code rolls over exactly on
            # time without asking the device. No serial traffic at all here.
            code = totp(secret, epoch_now, period, digits, state.algorithm or "sha1")
            self.local_label.setText("本地计算（与设备同源算法）")
        else:
            # Device-reported code is only valid for the period it was generated in.
            same_period = state.epoch >= 0 and (epoch_now // period) == (state.epoch // period)
            code = state.code if same_period and state.code else ""
            if not code:
                self._request_code()
                self.local_label.setText("等待设备返回本周期口令…")
            else:
                self.local_label.setText("口径来自设备（本次会话没有密钥副本）")

        if len(code) == 6:
            self.code_label.setText(f"{code[:3]} {code[3:]}")
        elif len(code) == 8:
            self.code_label.setText(f"{code[:4]} {code[4:]}")
        else:
            self.code_label.setText(code or "------")

    def _log(self, text: str, dim: bool = False, outgoing: bool = False) -> None:
        prefix = "" if dim else ("→ " if outgoing else "← ")
        self.log_view.appendPlainText(f"{prefix}{text}")
        self.log_view.moveCursor(QTextCursor.MoveOperation.End)

    def changeEvent(self, event) -> None:  # noqa: N802 - Qt naming
        # Coming back to the window is the cheapest moment to re-sync: the user is about
        # to look at the data anyway, and nothing is polled while it sits in the back.
        if event.type() == QEvent.Type.ActivationChange and self.isActiveWindow():
            if self._thread is not None:
                self._request_status()
                self._request_tokens()
                self._request_passwords()
        super().changeEvent(event)

    # ------------------------------------------------------------ access lock

    def _prompt_unlock(self) -> None:
        setting_up = "pin_hash" not in self._config
        while True:
            dialog = PinGate(self, setting_up)
            if dialog.exec() != QDialog.DialogCode.Accepted:
                self.close()  # refusing to unlock means refusing to run
                return
            pin = dialog.pin()
            if len(pin) < 4:
                QMessageBox.warning(self, "PIN 太短", "至少 4 位。")
                continue
            if setting_up:
                if pin != dialog.confirm_input.text():
                    QMessageBox.warning(self, "两次不一致", "请重新输入。")
                    continue
                salt = secrets.token_hex(16)
                self._config["pin_salt"] = salt
                self._config["pin_hash"] = hash_pin(pin, salt)
                save_config(self._config)
                self._apply_unlock(pin)
                return
            salt = self._config.get("pin_salt", "")
            if hash_pin(pin, salt) != self._config.get("pin_hash"):
                QMessageBox.warning(self, "PIN 不正确", "再试一次。")
                continue
            self._apply_unlock(pin)
            return

    def _apply_unlock(self, pin: str = "") -> None:
        self._unlocked = True
        self._last_activity = time.time()
        self._log("已解锁")
        if self._thread is not None:
            # Keep one PIN for both sides: the device keypad accepts the same digits, so it
            # can be unlocked without the PC as well.
            if pin:
                self._send(f"PWD SETPIN {pin}")
            self._send("PWD UNLOCK")

    def _lock(self, reason: str) -> None:
        if not self._unlocked:
            return
        self._unlocked = False
        # Drop what is on screen so a passer-by cannot read it while the dialog is up.
        self.code_label.setText("------")
        self.progress.setValue(0)
        self.local_label.setText("本地校验：-")
        self.token_list.clear()
        self.pwd_list.clear()
        if self._thread is not None:
            self._send("PWD LOCK")
        self._log(f"已锁定（{reason}）")
        self._prompt_unlock()

    def _check_idle(self) -> None:
        if not self._unlocked:
            return
        idle = int(self._config.get("idle_seconds", DEFAULT_IDLE_SECONDS))
        if time.time() - self._last_activity > idle:
            self._lock(f"空闲 {idle // 60} 分钟")

    def event(self, event) -> bool:  # noqa: N802 - Qt naming
        if event.type() in (
            QEvent.Type.KeyPress,
            QEvent.Type.MouseButtonPress,
            QEvent.Type.Wheel,
        ):
            self._last_activity = time.time()
        return super().event(event)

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
