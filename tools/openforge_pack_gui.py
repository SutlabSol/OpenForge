#!/usr/bin/env python3
"""OpenForge Community Asset Pack Compiler — Standalone Halo-Themed Desktop GUI.

Allows map creators to inspect any Halo 1 .map (Xbox v5, CE v609, PC v7, MCC v13),
select specific tags or all tags, strip shared Stock Xbox resources automatically,
compress with Zstd Level 19 into verified .ofpack archives, validate packs, and
generate GitHub Releases catalog.json files.
"""

from __future__ import annotations

import argparse
import sys
import threading
import tkinter as tk
from pathlib import Path
from tkinter import filedialog, messagebox, ttk

sys.path.insert(0, str(Path(__file__).resolve().parent))
import openforge_pack as ofp  # noqa: E402

BG_DARK = "#0A1424"
BG_CARD = "#11223A"
BG_INPUT = "#0C192C"
ACCENT = "#2895FF"
TEXT_MAIN = "#E8F2FF"
TEXT_DIM = "#8CB2D9"
GREEN = "#64FF9A"
WARN = "#FFD060"


class OpenForgePackCompilerApp(tk.Tk):
    def __init__(self, self_test: bool = False):
        super().__init__()
        self.title("OpenForge Asset Pack Compiler (Zstd-19)")
        self.geometry("1040x700")
        self.minsize(920, 620)
        self.configure(bg=BG_DARK)

        self.reader: ofp.HaloMapReader | None = None
        self.loaded_map_path: Path | None = None
        self.visible_tags: list[dict] = []
        self.checked_keys: set[tuple[str, str]] = set()

        self.var_map_path = tk.StringVar()
        self.var_stock_dir = tk.StringVar()
        self.var_strip_stock = tk.BooleanVar(value=True)
        self.var_search = tk.StringVar()
        self.var_group = tk.StringVar(value="ALL")

        self.var_id = tk.StringVar(value="custom_asset_pack")
        self.var_name = tk.StringVar(value="Custom Asset Pack")
        self.var_ver = tk.StringVar(value="1.0.0")
        self.var_author = tk.StringVar(value="OpenForge Creator")
        self.var_category = tk.StringVar(value="Map Pack")
        self.var_desc = tk.StringVar(value="Compiled with OpenForge Zstd-19 Asset Pack Compiler")
        self.var_codec = tk.StringVar(value="zstd")
        self.var_level = tk.IntVar(value=19)
        self.var_status = tk.StringVar(value="Ready — Load a .map file (Xbox v5, CE v609, PC v7, or MCC v13)")

        self._configure_styles()
        self._build_ui()

        if self_test:
            self.update_idletasks()
            self.update()
            self.after(120, self.destroy)

    def _configure_styles(self) -> None:
        style = ttk.Style(self)
        style.theme_use("clam")
        style.configure("TFrame", background=BG_DARK)
        style.configure("Card.TFrame", background=BG_CARD, relief="flat")
        style.configure("TLabel", background=BG_DARK, foreground=TEXT_MAIN, font=("Segoe UI", 9))
        style.configure("Card.TLabel", background=BG_CARD, foreground=TEXT_MAIN, font=("Segoe UI", 9))
        style.configure("Title.TLabel", background=BG_DARK, foreground=ACCENT, font=("Segoe UI Semibold", 13))
        style.configure("Sub.TLabel", background=BG_DARK, foreground=TEXT_DIM, font=("Segoe UI", 9))
        style.configure("CardHead.TLabel", background=BG_CARD, foreground=ACCENT, font=("Segoe UI Semibold", 10))
        style.configure("TButton", background="#1A3B66", foreground=TEXT_MAIN, font=("Segoe UI Semibold", 9), padding=6)
        style.map("TButton", background=[("active", ACCENT)], foreground=[("active", "#FFFFFF")])
        style.configure("Accent.TButton", background=ACCENT, foreground="#FFFFFF", font=("Segoe UI Semibold", 10), padding=8)
        style.map("Accent.TButton", background=[("active", "#42A5FF")])
        style.configure("TCheckbutton", background=BG_CARD, foreground=TEXT_MAIN, font=("Segoe UI", 9))

    def _build_ui(self) -> None:
        top = ttk.Frame(self, padding=(14, 10, 14, 6))
        top.pack(fill="x")
        ttk.Label(top, text="OPENFORGE ASSET PACK COMPILER", style="Title.TLabel").pack(side="left")
        ttk.Label(
            top,
            text="Zstd Level 19  |  Shared Stock Xbox Stripping  |  FNV1a-64 + CRC32 Dedup  |  SHA-256",
            style="Sub.TLabel",
        ).pack(side="right")

        # File Selection Card
        src_card = ttk.Frame(self, style="Card.TFrame", padding=10)
        src_card.pack(fill="x", padx=14, pady=4)
        src_card.columnconfigure(1, weight=1)

        ttk.Label(src_card, text="Source .map File:", style="Card.TLabel").grid(row=0, column=0, sticky="w", padx=4, pady=3)
        tk.Entry(src_card, textvariable=self.var_map_path, bg=BG_INPUT, fg=TEXT_MAIN, insertbackground=TEXT_MAIN, relief="flat").grid(
            row=0, column=1, sticky="ew", padx=6, pady=3, ipady=4
        )
        ttk.Button(src_card, text="Browse .map...", command=self._browse_map).grid(row=0, column=2, padx=4, pady=3)

        ttk.Label(src_card, text="Stock Xbox maps/:", style="Card.TLabel").grid(row=1, column=0, sticky="w", padx=4, pady=3)
        tk.Entry(src_card, textvariable=self.var_stock_dir, bg=BG_INPUT, fg=TEXT_MAIN, insertbackground=TEXT_MAIN, relief="flat").grid(
            row=1, column=1, sticky="ew", padx=6, pady=3, ipady=4
        )
        ttk.Button(src_card, text="Browse Folder...", command=self._browse_stock).grid(row=1, column=2, padx=4, pady=3)
        ttk.Checkbutton(
            src_card,
            text="Auto-strip dependencies already shipped in Stock Xbox maps/ (shrinks .ofpack significantly)",
            variable=self.var_strip_stock,
        ).grid(row=2, column=1, columnspan=2, sticky="w", padx=6, pady=(4, 0))

        # Split Main Area: Left Tag Picker + Right Pack Metadata & Telemetry
        mid = ttk.Frame(self, padding=(14, 6, 14, 6))
        mid.pack(fill="both", expand=True)
        mid.columnconfigure(0, weight=3)
        mid.columnconfigure(1, weight=2)
        mid.rowconfigure(0, weight=1)

        # Left Panel: Map Tag Inspector
        left = ttk.Frame(mid, style="Card.TFrame", padding=10)
        left.grid(row=0, column=0, sticky="nsew", padx=(0, 8))
        left.rowconfigure(2, weight=1)
        left.columnconfigure(0, weight=1)

        lhdr = ttk.Frame(left, style="Card.TFrame")
        lhdr.grid(row=0, column=0, sticky="ew", pady=(0, 6))
        ttk.Label(lhdr, text="MAP TAGS TO INCLUDE", style="CardHead.TLabel").pack(side="left")
        self.lbl_tag_cnt = ttk.Label(lhdr, text="0 / 0 selected", style="Card.TLabel", foreground=GREEN)
        self.lbl_tag_cnt.pack(side="right")

        filt = ttk.Frame(left, style="Card.TFrame")
        filt.grid(row=1, column=0, sticky="ew", pady=(0, 6))
        ttk.Label(filt, text="Filter:", style="Card.TLabel").pack(side="left", padx=(0, 4))
        e_search = tk.Entry(filt, textvariable=self.var_search, bg=BG_INPUT, fg=TEXT_MAIN, insertbackground=TEXT_MAIN, relief="flat", width=24)
        e_search.pack(side="left", fill="x", expand=True, ipady=3, padx=(0, 6))
        e_search.bind("<KeyRelease>", lambda _e: self._refresh_tag_listbox())

        cb_grp = ttk.Combobox(filt, textvariable=self.var_group, state="readonly", width=10,
                              values=["ALL", *sorted(ofp.INDEXABLE_GROUPS)])
        cb_grp.pack(side="left", padx=(0, 6))
        cb_grp.bind("<<ComboboxSelected>>", lambda _e: self._refresh_tag_listbox())
        ttk.Button(filt, text="Select All", command=self._select_all_visible).pack(side="left", padx=2)
        ttk.Button(filt, text="Clear", command=self._clear_selection).pack(side="left", padx=2)

        lb_frame = ttk.Frame(left, style="Card.TFrame")
        lb_frame.grid(row=2, column=0, sticky="nsew")
        lb_frame.rowconfigure(0, weight=1)
        lb_frame.columnconfigure(0, weight=1)
        self.listbox = tk.Listbox(
            lb_frame, selectmode="extended", bg=BG_INPUT, fg=TEXT_MAIN,
            selectbackground=ACCENT, selectforeground="#FFFFFF",
            font=("Consolas", 9), relief="flat", highlightthickness=0,
        )
        sb = ttk.Scrollbar(lb_frame, orient="vertical", command=self.listbox.yview)
        self.listbox.configure(yscrollcommand=sb.set)
        self.listbox.grid(row=0, column=0, sticky="nsew")
        sb.grid(row=0, column=1, sticky="ns")
        self.listbox.bind("<<ListboxSelect>>", lambda _e: self._on_listbox_select())

        # Right Panel: Metadata + Compression + Output Telemetry
        right = ttk.Frame(mid, style="Card.TFrame", padding=10)
        right.grid(row=0, column=1, sticky="nsew")
        right.columnconfigure(1, weight=1)

        ttk.Label(right, text="PACK METADATA & COMPRESSION", style="CardHead.TLabel").grid(
            row=0, column=0, columnspan=2, sticky="w", pady=(0, 8)
        )
        fields = [
            ("Pack ID:", self.var_id),
            ("Display Name:", self.var_name),
            ("Version:", self.var_ver),
            ("Author:", self.var_author),
            ("Category:", self.var_category),
            ("Description:", self.var_desc),
        ]
        for r_idx, (lbl, var) in enumerate(fields, start=1):
            ttk.Label(right, text=lbl, style="Card.TLabel").grid(row=r_idx, column=0, sticky="w", pady=3, padx=(0, 6))
            tk.Entry(right, textvariable=var, bg=BG_INPUT, fg=TEXT_MAIN, insertbackground=TEXT_MAIN, relief="flat").grid(
                row=r_idx, column=1, sticky="ew", pady=3, ipady=3
            )

        c_row = len(fields) + 1
        ttk.Label(right, text="Codec / Level:", style="Card.TLabel").grid(row=c_row, column=0, sticky="w", pady=4)
        c_box = ttk.Frame(right, style="Card.TFrame")
        c_box.grid(row=c_row, column=1, sticky="ew", pady=4)
        ttk.Combobox(c_box, textvariable=self.var_codec, values=["zstd", "zlib"], state="readonly", width=8).pack(side="left", padx=(0, 8))
        tk.Spinbox(c_box, from_=1, to=19, textvariable=self.var_level, width=5, bg=BG_INPUT, fg=TEXT_MAIN, relief="flat").pack(side="left")

        btn_row = c_row + 1
        self.btn_compile = ttk.Button(right, text="Compile .ofpack Archive...", style="Accent.TButton", command=self._compile_clicked)
        self.btn_compile.grid(
            row=btn_row, column=0, columnspan=2, sticky="ew", pady=(10, 6)
        )

        tools_row = btn_row + 1
        tbox = ttk.Frame(right, style="Card.TFrame")
        tbox.grid(row=tools_row, column=0, columnspan=2, sticky="ew", pady=2)
        ttk.Button(tbox, text="Validate .ofpack...", command=self._validate_clicked).pack(side="left", fill="x", expand=True, padx=(0, 4))
        ttk.Button(tbox, text="Build catalog.json...", command=self._catalog_clicked).pack(side="left", fill="x", expand=True, padx=(4, 0))

        log_row = tools_row + 1
        right.rowconfigure(log_row, weight=1)
        self.log = tk.Text(
            right, height=10, bg=BG_INPUT, fg=TEXT_MAIN, font=("Consolas", 9),
            relief="flat", wrap="word", state="disabled",
        )
        self.log.grid(row=log_row, column=0, columnspan=2, sticky="nsew", pady=(8, 0))

        # Status Bar
        bot = ttk.Frame(self, padding=(14, 4, 14, 8))
        bot.pack(fill="x")
        ttk.Label(bot, textvariable=self.var_status, foreground=WARN).pack(side="left")
        self.prog = ttk.Progressbar(bot, mode="indeterminate", length=180)
        self.prog.pack(side="right")

    def _append_log(self, msg: str) -> None:
        self.log.configure(state="normal")
        self.log.insert("end", msg + "\n")
        self.log.see("end")
        self.log.configure(state="disabled")

    def _browse_map(self) -> None:
        path = filedialog.askopenfilename(title="Select Halo .map File", filetypes=[("Halo Cache Map", "*.map"), ("All Files", "*.*")])
        if not path:
            return
        self.var_map_path.set(path)
        mp = Path(path)
        # Auto-detect sibling maps/ directory if stock dir blank
        if not self.var_stock_dir.get():
            for cand in [mp.parent / "maps", mp.parent.parent / "maps"]:
                if cand.is_dir() and (cand / "bloodgulch.map").is_file():
                    self.var_stock_dir.set(str(cand))
                    break
        try:
            self.reader = ofp.HaloMapReader(mp)
        except Exception as exc:
            messagebox.showerror("Open Map Error", str(exc))
            return
        self.loaded_map_path = mp
        self.checked_keys.clear()
        self.var_id.set(f"{self.reader.map_name}_pack".lower().replace(" ", "_"))
        self.var_name.set(f"{self.reader.map_name} Asset Pack")
        self._refresh_tag_listbox()
        self.var_status.set(f"Loaded {self.reader.map_name} [{self.reader.format_badge()} v{self.reader.version}] — {len(self.reader.indexable_tags())} indexable tags")
        self._append_log(f"Loaded {mp.name}: {self.reader.tag_count} total tags, {len(self.reader.indexable_tags())} indexable")

    def _browse_stock(self) -> None:
        d = filedialog.askdirectory(title="Select Stock Xbox maps/ Directory")
        if d:
            self.var_stock_dir.set(d)

    def _refresh_tag_listbox(self) -> None:
        self.listbox.delete(0, "end")
        self.visible_tags = []
        if not self.reader:
            self._update_sel_label()
            return
        q = self.var_search.get().strip().lower()
        g = self.var_group.get()
        for t in self.reader.indexable_tags():
            if g != "ALL" and t["group"] != g:
                continue
            if q and q not in t["tag_path"].lower():
                continue
            idx = len(self.visible_tags)
            self.visible_tags.append(t)
            self.listbox.insert("end", f"[{t['group']}] {t['tag_path']}")
            if (t["group"], t["tag_path"]) in self.checked_keys:
                self.listbox.select_set(idx)
        self._update_sel_label()

    def _on_listbox_select(self) -> None:
        sel = set(self.listbox.curselection())
        for idx, t in enumerate(self.visible_tags):
            k = (t["group"], t["tag_path"])
            if idx in sel:
                self.checked_keys.add(k)
            else:
                self.checked_keys.discard(k)
        self._update_sel_label()

    def _select_all_visible(self) -> None:
        self.listbox.select_set(0, "end")
        for t in self.visible_tags:
            self.checked_keys.add((t["group"], t["tag_path"]))
        self._update_sel_label()

    def _clear_selection(self) -> None:
        self.listbox.selection_clear(0, "end")
        for t in self.visible_tags:
            self.checked_keys.discard((t["group"], t["tag_path"]))
        self._update_sel_label()

    def _update_sel_label(self) -> None:
        vis_sel = len(self.listbox.curselection())
        self.lbl_tag_cnt.configure(text=f"{len(self.checked_keys)} total ({vis_sel}/{len(self.visible_tags)} shown)")

    def _safe_after(self, callback) -> None:
        try:
            self.after(0, callback)
        except tk.TclError:
            pass

    def _compile_clicked(self) -> None:
        if not self.reader:
            messagebox.showwarning("No Map Loaded", "Load a .map file first.")
            return
        map_p = Path(self.var_map_path.get())
        if self.loaded_map_path is not None and map_p != self.loaded_map_path:
            messagebox.showwarning("Map Path Changed", "The map path field does not match the loaded map. Browse and load the map again.")
            return
        selected = sorted(self.checked_keys)
        if not selected:
            if not self.visible_tags:
                messagebox.showwarning("No Tags Selected", "No tags match the current filter to compile.")
                return
            if not messagebox.askyesno("No Tags Highlighted", "No specific tags checked — compile ALL visible tags?"):
                return
            selected = [(t["group"], t["tag_path"]) for t in self.visible_tags]

        all_idx = self.reader.indexable_tags()
        all_keys = {(ofp.norm_group(t["group"]), t["tag_path"].lower()) for t in all_idx}
        sel_keys = {(ofp.norm_group(g), p.lower()) for g, p in selected}
        include_all = bool(all_keys) and sel_keys >= all_keys

        if not selected:
            messagebox.showwarning("No Tags Selected", "Select at least one tag to compile.")
            return

        default_name = f"{self.var_id.get().strip() or 'pack'}-v{self.var_ver.get().strip() or '1.0.0'}.ofpack"
        out = filedialog.asksaveasfilename(
            title="Save .ofpack Archive",
            defaultextension=".ofpack",
            initialfile=default_name,
            filetypes=[("OpenForge Asset Pack", "*.ofpack")],
        )
        if not out:
            return

        stock_dir = Path(self.var_stock_dir.get()) if (self.var_strip_stock.get() and self.var_stock_dir.get().strip()) else None
        meta = {
            "id": self.var_id.get().strip(),
            "name": self.var_name.get().strip(),
            "version": self.var_ver.get().strip(),
            "author": self.var_author.get().strip(),
            "category": self.var_category.get().strip(),
            "description": self.var_desc.get().strip(),
        }
        codec = self.var_codec.get()
        try:
            level = max(1, min(19, int(self.var_level.get())))
        except (ValueError, tk.TclError):
            level = 19
            self.var_level.set(level)
        out_p = Path(out)

        self.btn_compile.configure(state="disabled")
        self.prog.start(12)
        self.var_status.set(f"Compiling {len(selected)} root tags with {codec} level {level}...")

        def worker():
            try:
                res = ofp.compile_map_to_ofpack(
                    map_p, out_p,
                    selected_tags=None if include_all else selected,
                    include_all=include_all,
                    stock_maps_dir=stock_dir,
                    meta=meta, codec_pref=codec, level=level,
                    expand_related_tags=not include_all,
                    progress_cb=lambda m: self._safe_after(lambda msg=m: self.var_status.set(msg)),
                )
                ofp.validate_ofpack(out_p)
                self._safe_after(lambda: self._on_compile_done(out_p, res, None))
            except Exception as exc:
                self._safe_after(lambda e=exc: self._on_compile_done(out_p, None, e))

        threading.Thread(target=worker, daemon=True).start()

    def _on_compile_done(self, out_p: Path, res: dict | None, err: Exception | None) -> None:
        try:
            self.prog.stop()
            self.btn_compile.configure(state="normal")
            if err:
                self.var_status.set(f"Compile failed: {err}")
                self._append_log(f"ERROR: {err}")
                messagebox.showerror("Compile Error", str(err))
                return
            raw_kb = max(1, res["total_raw_bytes"] // 1024)
            st_kb = max(1, res["size_bytes"] // 1024)
            ratio = (100.0 * res["size_bytes"] / max(1, res["total_raw_bytes"]))
            summary = (
                f"OK {out_p.name}: {res['entry_count']} entries, {res['chunk_count']} chunks | "
                f"{raw_kb} KB -> {st_kb} KB ({ratio:.1f}%) | dedup={res['internal_dedup_hits']} | "
                f"stock_stripped={res['stock_stripped_count']} | sha256={res['sha256'][:16]}..."
            )
            self.var_status.set(summary)
            self._append_log(summary)
            messagebox.showinfo("Pack Compiled & Verified", summary)
        finally:
            self.btn_compile.configure(state="normal")

    def _validate_clicked(self) -> None:
        path = filedialog.askopenfilename(title="Validate .ofpack", filetypes=[("OpenForge Asset Pack", "*.ofpack")])
        if not path:
            return
        try:
            res = ofp.validate_ofpack(Path(path))
            msg = f"VALID: {res['manifest'].get('id')} v{res['manifest'].get('version')} — {res['entries']} entries, {res['chunks']} chunks, SHA-256 {res['sha256'][:16]}..."
            self.var_status.set(msg)
            self._append_log(msg)
            messagebox.showinfo("Valid Asset Pack", msg)
        except Exception as exc:
            messagebox.showerror("Validation Failed", str(exc))

    def _catalog_clicked(self) -> None:
        packs_dir = filedialog.askdirectory(title="Select Folder Containing .ofpack Files")
        if not packs_dir:
            return
        out_json = filedialog.asksaveasfilename(
            title="Save catalog.json",
            defaultextension=".json",
            initialfile="catalog.json",
            initialdir=packs_dir,
            filetypes=[("JSON", "*.json")],
        )
        if not out_json:
            return
        try:
            cat = ofp.generate_catalog_from_ofpacks(Path(packs_dir), Path(out_json))
            msg = f"Generated catalog.json with {len(cat['packs'])} verified .ofpack pack(s)"
            self.var_status.set(msg)
            self._append_log(msg)
            messagebox.showinfo("Catalog Ready", msg)
        except Exception as exc:
            messagebox.showerror("Catalog Error", str(exc))


def main() -> None:
    ap = argparse.ArgumentParser(description="OpenForge Desktop Asset Pack Compiler GUI")
    ap.add_argument("--self-test", action="store_true", help="Initialize UI cleanly and exit 0")
    args = ap.parse_args()
    app = OpenForgePackCompilerApp(self_test=args.self_test)
    app.mainloop()


if __name__ == "__main__":
    main()
