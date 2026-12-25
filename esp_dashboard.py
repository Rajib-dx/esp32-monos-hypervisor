import tkinter as tk
from tkinter import ttk, filedialog
import socket
import serial
import urllib.request
import threading
import json
import os
import time

USB_PORT = "COM5"
USB_BAUD = 115200
UDP_PORT = 9000
OTA_PORT = 8080

PERIP_BITS = {
    0: "TIMERS", 1: "SPI01", 2: "UART0", 3: "WDG", 4: "I2S0",
    5: "UART1", 6: "SPI2", 7: "I2C_EXT0", 8: "UHCI0", 9: "RMT",
    10: "PCNT", 11: "LEDC", 12: "UHCI1", 13: "TIMERGROUP", 14: "EFUSE",
    15: "TIMERGROUP1", 16: "SPI3", 17: "PWM0", 18: "I2C_EXT1", 19: "TWAI(CAN)",
    20: "PWM1", 21: "I2S1", 22: "SPI_DMA", 23: "UART2", 24: "UART_MEM"
}


class HybridMonOSApp:
    def __init__(self, root):
        self.root = root
        self.root.title("ESP-MonOS Hybrid | Auto Wi-Fi/USB Silicon Hypervisor & OTA Flasher")
        self.root.geometry("1300x870")
        self.root.configure(bg="#0b0f17")

        self.esp_ip = None
        self.last_wifi_seen = 0.0
        self.ser = None
        self.stop_event = threading.Event()
        self.paused = False
        self.gpio_out_val = 0

        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
        self.sock.bind(("0.0.0.0", UDP_PORT))
        self.sock.settimeout(0.25)

        self._setup_styles()
        self._build_ui()
        self._start_transports()

    def _setup_styles(self):
        style = ttk.Style()
        style.theme_use("clam")
        style.configure("Treeview", background="#090d14", foreground="#e2e8f0", fieldbackground="#090d14",
                        rowheight=23, font=("Consolas", 9))
        style.configure("Treeview.Heading", background="#1e293b", foreground="#38bdf8", font=("Segoe UI", 9, "bold"))

    def _build_ui(self):
        # --- TOP BAR: TRANSPORT STATUS & OTA FLASHER ---
        top = tk.Frame(self.root, bg="#131a26", highlightbackground="#233047", highlightthickness=1, padx=12, pady=8)
        top.pack(fill="x", padx=10, pady=(10, 6))

        self.lbl_status = tk.Label(top, text="Scanning Wi-Fi UDP :9000 & USB COM5...", bg="#131a26", fg="#38bdf8",
                                   font=("Consolas", 10, "bold"))
        self.lbl_status.pack(side="left")

        btns = tk.Frame(top, bg="#131a26")
        btns.pack(side="right")

        tk.Button(btns, text="FLASH OTA (.bin)", bg="#14532d", fg="#4ade80", font=("Segoe UI", 9, "bold"),
                  relief="flat", padx=12, pady=4, command=self.trigger_ota_flash).pack(side="left", padx=4)

        for mhz in (80, 160, 240):
            tk.Button(btns, text=f"{mhz} MHz", bg="#1e293b", fg="#e2e8f0", relief="flat",
                      padx=8, pady=4, command=lambda m=mhz: self.send_cmd(f"CLK {m}")).pack(side="left", padx=2)

        self.btn_freeze = tk.Button(btns, text="FREEZE", bg="#1e293b", fg="#f59e0b", relief="flat",
                                    padx=9, pady=4, command=self.toggle_freeze)
        self.btn_freeze.pack(side="left", padx=4)

        tk.Button(btns, text="REBOOT", bg="#3f151b", fg="#f87171", relief="flat",
                  padx=9, pady=4, command=lambda: self.send_cmd("REBOOT")).pack(side="left", padx=2)

        # --- MAIN WORKSPACE ---
        main = tk.Frame(self.root, bg="#0b0f17")
        main.pack(fill="both", expand=True, padx=10, pady=4)

        left = tk.Frame(main, bg="#0b0f17")
        left.pack(side="left", fill="both", expand=True, padx=(0, 6))

        right = tk.Frame(main, bg="#0b0f17")
        right.pack(side="right", fill="both", expand=True, padx=(6, 0))

        # Left 1: Clocks & Peripherals
        c_clk = self._make_card(left, "CLOCKS, PERIPHERAL GATES & MEMORY")
        self.lbl_clocks = tk.Label(c_clk, text="Link: -- | CPU: -- MHz | CCOUNT: -- | Temp: --", bg="#131a26", fg="#e2e8f0", font=("Consolas", 10), anchor="w")
        self.lbl_clocks.pack(fill="x", pady=2)
        self.lbl_mem = tk.Label(c_clk, text="DRAM Free: -- | Largest Block: -- | IRAM Free: --", bg="#131a26", fg="#a7f3d0", font=("Consolas", 10), anchor="w")
        self.lbl_mem.pack(fill="x", pady=2)
        self.lbl_perips = tk.Label(c_clk, text="Active Clock Gates: --", bg="#131a26", fg="#94a3b8", font=("Consolas", 9), wraplength=560, justify="left", anchor="w")
        self.lbl_perips.pack(fill="x", pady=3)

        # Left 2: Watchpoints & NVS Wi-Fi Provisioning
        c_watch = self._make_card(left, "LIVE FIRMWARE WATCHPOINTS & NVS WI-FI PROVISIONING")
        self.tree_watch = ttk.Treeview(c_watch, columns=("var", "val", "mode"), show="headings", height=4)
        self.tree_watch.heading("var", text="C VARIABLE")
        self.tree_watch.heading("val", text="LIVE VALUE")
        self.tree_watch.heading("mode", text="ACCESS")
        self.tree_watch.column("var", width=180, anchor="w")
        self.tree_watch.column("val", width=130, anchor="center")
        self.tree_watch.column("mode", width=90, anchor="center")
        self.tree_watch.pack(fill="x")

        tune_bar = tk.Frame(c_watch, bg="#131a26")
        tune_bar.pack(fill="x", pady=(6, 2))
        tk.Label(tune_bar, text="Var:", bg="#131a26", fg="#94a3b8", font=("Consolas", 9)).pack(side="left")
        self.ent_wvar = tk.Entry(tune_bar, bg="#090d14", fg="#e2e8f0", insertbackground="#38bdf8", font=("Consolas", 9), width=14, relief="flat")
        self.ent_wvar.insert(0, "pwm_duty")
        self.ent_wvar.pack(side="left", padx=4)
        tk.Label(tune_bar, text="Val:", bg="#131a26", fg="#94a3b8", font=("Consolas", 9)).pack(side="left")
        self.ent_wval = tk.Entry(tune_bar, bg="#090d14", fg="#e2e8f0", insertbackground="#38bdf8", font=("Consolas", 9), width=9, relief="flat")
        self.ent_wval.insert(0, "512")
        self.ent_wval.pack(side="left", padx=4)
        tk.Button(tune_bar, text="SETVAR", bg="#1e293b", fg="#38bdf8", relief="flat", padx=8,
                  command=self._set_watch_var).pack(side="left", padx=4)

        wifi_bar = tk.Frame(c_watch, bg="#131a26")
        wifi_bar.pack(fill="x", pady=(4, 0))
        tk.Label(wifi_bar, text="NVS Wi-Fi SSID:", bg="#131a26", fg="#f59e0b", font=("Consolas", 9)).pack(side="left")
        self.ent_ssid = tk.Entry(wifi_bar, bg="#090d14", fg="#e2e8f0", insertbackground="#38bdf8", font=("Consolas", 9), width=14, relief="flat")
        self.ent_ssid.pack(side="left", padx=4)
        tk.Label(wifi_bar, text="Pass:", bg="#131a26", fg="#f59e0b", font=("Consolas", 9)).pack(side="left")
        self.ent_pass = tk.Entry(wifi_bar, bg="#090d14", fg="#e2e8f0", insertbackground="#38bdf8", font=("Consolas", 9), width=14, show="*", relief="flat")
        self.ent_pass.pack(side="left", padx=4)
        tk.Button(wifi_bar, text="Save to ESP32 NVS", bg="#1e293b", fg="#22c55e", relief="flat", padx=8,
                  command=self._save_wifi_nvs).pack(side="left", padx=4)

        # Left 3: GPIO Matrix
        c_gpio = self._make_card(left, "GPIO MATRIX (BIT 2 = PWM / LED OUTPUT)")
        grid_pins = tk.Frame(c_gpio, bg="#131a26")
        grid_pins.pack(fill="x", pady=4)
        self.pin_buttons = {}
        for idx in range(32):
            bit = 31 - idx
            btn = tk.Button(grid_pins, text=f"{bit:02d}", width=3, bg="#090d14", fg="#64748b",
                            font=("Consolas", 8, "bold"), relief="flat",
                            command=lambda b=bit: self.toggle_gpio_bit(b))
            btn.grid(row=idx // 16, column=idx % 16, padx=1, pady=2)
            self.pin_buttons[bit] = btn

        # Right 1: Dual-Core FreeRTOS Scheduler
        c_tasks = self._make_card(right, "FREERTOS DUAL-CORE TASK SCHEDULER")
        self.tree_tasks = ttk.Treeview(c_tasks, columns=("name", "core", "prio", "stack", "cpu"), show="headings", height=8)
        for c, title, w in [("name", "TASK", 145), ("core", "CORE", 65), ("prio", "PRIO", 55),
                            ("stack", "FREE STACK (B)", 115), ("cpu", "CPU %", 75)]:
            self.tree_tasks.heading(c, text=title)
            self.tree_tasks.column(c, width=w, anchor="center" if c != "name" else "w")
        self.tree_tasks.pack(fill="both", expand=True)

        # Right 2: Dual-Slot OTA Partition Map
        c_parts = self._make_card(right, "DUAL-SLOT OTA PARTITION MAP")
        self.tree_parts = ttk.Treeview(c_parts, columns=("label", "type", "addr", "size"), show="headings", height=6)
        for c, title, w in [("label", "PARTITION", 120), ("type", "TYPE/SUB", 90),
                            ("addr", "OFFSET", 100), ("size", "SIZE (KB)", 90)]:
            self.tree_parts.heading(c, text=title)
            self.tree_parts.column(c, width=w, anchor="center" if c != "label" else "w")
        self.tree_parts.pack(fill="both", expand=True)

        # Bottom Console
        bot = tk.Frame(self.root, bg="#131a26", highlightbackground="#233047", highlightthickness=1, padx=10, pady=8)
        bot.pack(fill="x", padx=10, pady=(4, 10))
        self.txt_console = tk.Text(bot, height=5, bg="#090d14", fg="#cbd5e1", font=("Consolas", 9),
                                   relief="flat", highlightthickness=1, highlightbackground="#233047")
        self.txt_console.pack(fill="x", pady=(0, 5))

        cmd_bar = tk.Frame(bot, bg="#131a26")
        cmd_bar.pack(fill="x")
        tk.Label(cmd_bar, text="HYBRID-OS >", bg="#131a26", fg="#38bdf8", font=("Consolas", 10, "bold")).pack(side="left")
        self.entry_cmd = tk.Entry(cmd_bar, bg="#090d14", fg="#e2e8f0", insertbackground="#38bdf8", font=("Consolas", 10), relief="flat")
        self.entry_cmd.pack(side="left", fill="x", expand=True, padx=8, ipady=4)
        self.entry_cmd.bind("<Return>", self._on_enter_cmd)

    def _make_card(self, parent, title):
        frame = tk.Frame(parent, bg="#131a26", highlightbackground="#233047", highlightthickness=1, padx=10, pady=7)
        frame.pack(fill="both", expand=True, pady=4)
        tk.Label(frame, text=title, bg="#131a26", fg="#38bdf8", font=("Segoe UI", 9, "bold"), anchor="w").pack(fill="x", pady=(0, 4))
        return frame

    def log_console(self, msg):
        self.txt_console.insert("end", msg + "\n")
        self.txt_console.see("end")

    def _start_transports(self):
        threading.Thread(target=self._udp_listener, daemon=True).start()
        threading.Thread(target=self._usb_listener, daemon=True).start()
        self.sock.sendto(b"HELLO\n", ("255.255.255.255", UDP_PORT))

    def _wifi_active(self):
        return (self.esp_ip is not None) and ((time.time() - self.last_wifi_seen) < 2.5)

    def send_cmd(self, cmd):
        payload = (cmd.strip() + "\n").encode("utf-8")
        if self._wifi_active():
            self.sock.sendto(payload, (self.esp_ip, UDP_PORT))
            self.log_console(f"[WIFI >>] {cmd}")
        elif self.ser and self.ser.is_open:
            self.ser.write(payload)
            self.log_console(f"[USB >>] {cmd}")
        else:
            self.sock.sendto(payload, ("255.255.255.255", UDP_PORT))
            self.log_console(f"[BCAST >>] {cmd}")

    def _on_enter_cmd(self, _event):
        cmd = self.entry_cmd.get().strip()
        if cmd:
            self.entry_cmd.delete(0, "end")
            self.send_cmd(cmd)

    def _set_watch_var(self):
        v = self.ent_wvar.get().strip()
        val = self.ent_wval.get().strip()
        if v and val:
            self.send_cmd(f"SETVAR {v} {val}")

    def _save_wifi_nvs(self):
        s = self.ent_ssid.get().strip()
        p = self.ent_pass.get().strip()
        if s and p:
            self.send_cmd(f"WIFICFG {s} {p}")
            self.ent_pass.delete(0, "end")

    def toggle_freeze(self):
        self.paused = not self.paused
        self.btn_freeze.config(text="RESUME" if self.paused else "FREEZE", fg="#22c55e" if self.paused else "#f59e0b")

    def toggle_gpio_bit(self, bit):
        new_val = self.gpio_out_val ^ (1 << bit)
        self.send_cmd(f"POKE 0x3FF44004 0x{new_val:08X}")

    def trigger_ota_flash(self):
        if not self._wifi_active():
            self.log_console("[ERR] Wireless OTA requires active Wi-Fi link. Provision Wi-Fi via NVS first!")
            return
        bin_path = filedialog.askopenfilename(
            title="Select Compiled ESP32 Firmware (.bin)",
            initialdir=os.path.join(os.getcwd(), ".pio", "build", "esp32dev"),
            filetypes=[("ESP32 Firmware Binary", "*.bin"), ("All Files", "*.*")]
        )
        if not bin_path or not os.path.exists(bin_path):
            return
        threading.Thread(target=self._ota_upload_worker, args=(bin_path,), daemon=True).start()

    def _ota_upload_worker(self, bin_path):
        try:
            with open(bin_path, "rb") as f:
                fw_data = f.read()
            url = f"http://{self.esp_ip}:{OTA_PORT}/ota"
            self.root.after(0, self.log_console, f"[OTA] Streaming {len(fw_data):,} bytes ({os.path.basename(bin_path)}) to {url}...")
            req = urllib.request.Request(url, data=fw_data, method="POST")
            req.add_header("Content-Type", "application/octet-stream")
            with urllib.request.urlopen(req, timeout=20) as resp:
                result = resp.read().decode("utf-8", errors="ignore")
                self.root.after(0, self.log_console, f"[OTA] {result} — Rebooting target wirelessly...")
        except Exception as e:
            self.root.after(0, self.log_console, f"[OTA ERR] {e}")

    def _udp_listener(self):
        while not self.stop_event.is_set():
            try:
                raw, addr = self.sock.recvfrom(4096)
                self.esp_ip = addr[0]
                self.last_wifi_seen = time.time()
                line = raw.decode("utf-8", errors="ignore").strip()
                json_start = line.find("{")
                if json_start != -1:
                    self.root.after(0, self._handle_packet, json.loads(line[json_start:]), "WIFI")
            except socket.timeout:
                continue
            except Exception:
                if self.stop_event.is_set():
                    break

    def _usb_listener(self):
        last_err = ""
        while not self.stop_event.is_set():
            try:
                if self.ser is None or not self.ser.is_open:
                    s = serial.Serial()
                    s.port = USB_PORT
                    s.baudrate = USB_BAUD
                    s.timeout = 0.25
                    s.dtr = False
                    s.rts = False
                    s.open()
                    # Clean EN reset pulse so ESP32 emits fresh STATIC & PARTS packets on connect
                    s.rts = True
                    time.sleep(0.05)
                    s.rts = False
                    self.ser = s
                    last_err = ""
                    self.root.after(0, self.log_console, f"[USB] Connected to {USB_PORT} @ {USB_BAUD} baud.")
                raw = self.ser.readline()
                if not raw:
                    continue
                line = raw.decode("utf-8", errors="ignore").strip()
                if not line:
                    continue
                # Extract JSON even if prefixed by ESP-IDF boot ROM characters
                json_start = line.find("{")
                if json_start != -1:
                    payload = line[json_start:]
                    if not self._wifi_active():
                        self.root.after(0, self._handle_packet, json.loads(payload), "USB")
                else:
                    self.root.after(0, self.log_console, f"[BOOT/UART] {line}")
            except Exception as e:
                self.ser = None
                err_str = str(e)
                if err_str != last_err:
                    last_err = err_str
                    self.root.after(0, self.log_console, f"[USB ERR] {err_str}")
                time.sleep(1.0)

    def _handle_packet(self, data, source):
        ptype = data.get("type")
        if ptype == "STATIC":
            self.lbl_status.config(
                text=f"ACTIVE LINK: [{source}] | IP: {data.get('ip', 'N/A')} | Slot: [{data['slot']}] | Rev v{data['rev']} | Boots: {data['boots']}",
                fg="#4ade80" if source == "WIFI" else "#38bdf8"
            )
        elif ptype == "PARTS":
            self.tree_parts.delete(*self.tree_parts.get_children())
            for item in data.get("items", []):
                self.tree_parts.insert("", "end", values=(
                    item["label"], f"{item['type']}/{item['subtype']}", item["addr"], f"{item['size'] // 1024} KB"
                ))
        elif ptype == "PEEK":
            self.log_console(f"[PEEK] {data['addr']} = {data['val']} (bin: {int(data['val'], 16):032b})")
        elif ptype == "POKE":
            self.log_console(f"[POKE] {data['addr']} -> {data['val']}")
        elif ptype == "LOG":
            self.log_console(f"[{data['level']}] {data['msg']}")
        elif ptype == "TELEM" and not self.paused:
            self._update_telem(data, source)

    def _update_telem(self, t, source):
        if t.get("ip") and t["ip"] != "0.0.0.0":
            self.esp_ip = t["ip"]
        self.lbl_clocks.config(text=f"Link: {source} ({self.esp_ip}) | CPU: {t['cpu_mhz']} MHz | CCOUNT: {t['ccount']:,} | Temp: {t['temp_raw']}")
        frag = 100.0 * (1.0 - (t["dram_max"] / max(1, t["dram_free"])))
        self.lbl_mem.config(text=f"DRAM Free: {t['dram_free']:,} B (Max: {t['dram_max']:,} B, Frag: {frag:.1f}%) | IRAM: {t['iram_free']:,} B")

        val = int(t["perip_clk"], 16)
        active = [name for bit, name in PERIP_BITS.items() if (val >> bit) & 1]
        self.lbl_perips.config(text=f"Active Gates ({t['perip_clk']}): {', '.join(active)}")

        self.tree_watch.delete(*self.tree_watch.get_children())
        for w in t.get("watch", []):
            self.tree_watch.insert("", "end", values=(w["n"], w["v"], "R/W" if w["w"] else "R/O"))

        gpio_in = int(t["gpio_in"], 16)
        self.gpio_out_val = int(t["gpio_out"], 16)
        gpio_en = int(t["gpio_en"], 16)
        for bit, btn in self.pin_buttons.items():
            if (gpio_in >> bit) & 1:
                btn.config(bg="#22c55e", fg="#0b0f17")
            elif (gpio_en >> bit) & 1:
                btn.config(bg="#1e3a5f", fg="#38bdf8")
            else:
                btn.config(bg="#090d14", fg="#64748b")

        self.tree_tasks.delete(*self.tree_tasks.get_children())
        for task in t.get("tasks", []):
            core_str = "ANY" if task["c"] == -1 else f"Core {task['c']}"
            self.tree_tasks.insert("", "end", values=(
                task["n"], core_str, task["p"], f"{task['hwm']:,}", f"{task['cpu']:.1f}%"
            ))

    def on_close(self):
        self.stop_event.set()
        self.sock.close()
        if self.ser and self.ser.is_open:
            self.ser.close()
        self.root.destroy()


if __name__ == "__main__":
    root = tk.Tk()
    app = HybridMonOSApp(root)
    root.protocol("WM_DELETE_WINDOW", app.on_close)
    root.mainloop()