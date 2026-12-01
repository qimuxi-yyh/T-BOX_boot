#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
Keil MDK (.uvprojx) 项目 VS Code clangd 代码导航修复脚本。

功能说明：
1. 解析 Keil MDK (.uvprojx) 工程的目标配置、宏定义、取消宏定义、包含路径、
   语言标准及组/文件级覆盖与构建排除项。
2. 动态定位本机 arm-none-eabi-gcc 并查询真实嵌入式系统头文件目录，
   生成仅用于编辑器解析的 compile_commands.json、.clangd 与 .vscode/settings.json，
   不修改任何固件源码、SDK 头文件、Keil 工程或全局 VS Code 配置。
3. 支持 --dry-run 预览、幂等写入（内容未变时不重写/不重复备份），
   以及带哈希校验的安全回滚（--restore 默认拒绝覆盖用户后续手动编辑）。
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import xml.etree.ElementTree as ET


MANIFEST_REL = Path(".vscode") / ".navigation_manifest.json"
BACKUP_DIR_REL = Path(".vscode") / ".navigation_backups"


def sha256_bytes(data: bytes) -> str:
    """计算字节序列的 SHA-256 摘要。"""
    return hashlib.sha256(data).hexdigest()


def strip_jsonc(text: str) -> tuple[str, bool]:
    """去除 JSONC 注释与尾随逗号，返回 (标准JSON文本, 是否包含注释或尾逗号)。"""
    has_non_strict = False
    out: list[str] = []
    i = 0
    n = len(text)
    in_str = False
    escape = False

    while i < n:
        ch = text[i]
        if in_str:
            out.append(ch)
            if escape:
                escape = False
            elif ch == "\\":
                escape = True
            elif ch == '"':
                in_str = False
            i += 1
            continue

        if ch == '"':
            in_str = True
            out.append(ch)
            i += 1
        elif ch == "/" and i + 1 < n and text[i + 1] == "/":
            has_non_strict = True
            i += 2
            while i < n and text[i] not in ("\r", "\n"):
                i += 1
        elif ch == "/" and i + 1 < n and text[i + 1] == "*":
            has_non_strict = True
            i += 2
            while i + 1 < n and not (text[i] == "*" and text[i + 1] == "/"):
                i += 1
            i += 2
        else:
            out.append(ch)
            i += 1

    no_comments = "".join(out)
    cleaned, count = re.subn(r",(\s*[}\]])", r"\1", no_comments)
    if count > 0:
        has_non_strict = True
    return cleaned, has_non_strict


def parse_cpu_flag(cpu_str: str) -> str:
    """从 Keil Cpu 字段解析 Cortex-M 系列 -mcpu 参数。"""
    m = re.search(r'CPUTYPE\("([^"]+)"\)', cpu_str or "", re.IGNORECASE)
    if not m:
        return "cortex-m3"
    raw = m.group(1).strip().lower()
    raw = raw.replace(" ", "")
    return raw


def split_keil_list(raw: str | None, sep: str) -> list[str]:
    """拆分 Keil 逗号/分号分隔列表并去除空白。"""
    if not raw:
        return []
    return [item.strip() for item in raw.split(sep) if item.strip()]


def split_keil_defines(raw: str | None) -> list[str]:
    """拆分 Keil Define 字段（支持逗号或空格分隔）。"""
    if not raw:
        return []
    tokens = [tok.strip() for tok in re.split(r"[,\s]+", raw.strip()) if tok.strip()]
    return tokens


def find_uvprojx(root_dir: Path, explicit: str | None) -> Path:
    """定位 Keil .uvprojx 工程文件。"""
    if explicit:
        p = Path(explicit)
        if not p.is_absolute():
            p = (root_dir / p).resolve()
        if not p.exists():
            raise FileNotFoundError(f"指定的 Keil 工程文件不存在: {p}")
        return p

    candidates = sorted(root_dir.glob("Projects/**/*.uvprojx"))
    if not candidates:
        candidates = sorted(root_dir.glob("**/*.uvprojx"))
    if not candidates:
        raise FileNotFoundError(f"在项目目录 {root_dir} 下未找到任何 .uvprojx 工程文件")
    return candidates[0].resolve()


def find_arm_gcc(explicit: str | None) -> Path:
    """定位用于编辑器解析系统头文件的 arm-none-eabi-gcc。"""
    if explicit:
        p = Path(explicit).expanduser().resolve()
        if not p.exists():
            raise FileNotFoundError(f"指定的编译器路径不存在: {p}")
        return p

    found = shutil.which("arm-none-eabi-gcc")
    if found:
        return Path(found).resolve()

    raise FileNotFoundError(
        "未在 PATH 中找到 arm-none-eabi-gcc，请通过 --compiler 参数指定交叉编译器路径。"
    )


def find_keil_armclang_include(explicit_keil_root: str | None = None) -> Path | None:
    """动态定位 Keil ARMCLANG include 目录（用于 cmsis_armclang.h 所需的 arm_compat.h）。"""
    candidates: list[Path] = []

    if explicit_keil_root:
        root = Path(explicit_keil_root).expanduser().resolve()
        candidates.extend([root / "ARM" / "ARMCLANG" / "include", root / "include", root])

    env_keil = os.environ.get("KEIL_ROOT")
    if env_keil:
        root = Path(env_keil).expanduser().resolve()
        candidates.append(root / "ARM" / "ARMCLANG" / "include")

    armclang_bin = shutil.which("armclang")
    if armclang_bin:
        candidates.append(Path(armclang_bin).resolve().parent.parent / "include")

    if os.name == "nt":
        try:
            import winreg  # type: ignore

            for hive in (winreg.HKEY_LOCAL_MACHINE, winreg.HKEY_CURRENT_USER):
                for subkey in (
                    r"SOFTWARE\Keil\Products\MDK",
                    r"SOFTWARE\WOW6432Node\Keil\Products\MDK",
                ):
                    try:
                        with winreg.OpenKey(hive, subkey) as key:
                            val, _ = winreg.QueryValueEx(key, "Path")
                            if val:
                                candidates.append(Path(val) / "ARMCLANG" / "include")
                                candidates.append(Path(val).parent / "ARM" / "ARMCLANG" / "include")
                    except OSError:
                        pass
        except ImportError:
            pass

        for drive in ("C", "D", "E", "F"):
            for folder in ("Keil_v5", "Keil"):
                candidates.append(Path(f"{drive}:\\{folder}\\ARM\\ARMCLANG\\include"))

    seen: set[Path] = set()
    for cand in candidates:
        resolved = cand.resolve()
        if resolved in seen:
            continue
        seen.add(resolved)
        if resolved.exists() and (resolved / "arm_compat.h").exists():
            return resolved
    return None


def needs_armclang_cmsis_compat(include_dirs: list[Path]) -> bool:
    """判断项目 CMSIS 目录是否缺少 cmsis_gcc.h 但包含 cmsis_armclang.h。"""
    has_gcc = any((d / "cmsis_gcc.h").exists() for d in include_dirs)
    has_armclang = any((d / "cmsis_armclang.h").exists() for d in include_dirs)
    return (not has_gcc) and has_armclang


def query_gcc_system_includes(compiler: Path, cpu: str) -> list[Path]:
    """向 arm-none-eabi-gcc 动态查询对应目标架构的 C 系统头目录。"""
    null_dev = "NUL" if os.name == "nt" else "/dev/null"
    cmd = [
        str(compiler),
        f"-mcpu={cpu}",
        "-mthumb",
        "-E",
        "-x",
        "c",
        "-v",
        null_dev,
    ]
    proc = subprocess.run(
        cmd,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        encoding="utf-8",
        errors="replace",
        check=False,
    )
    if proc.returncode != 0:
        raise RuntimeError(
            f"查询编译器系统头失败 ({compiler}):\n{proc.stderr.strip()}"
        )

    includes: list[Path] = []
    in_section = False
    for line in proc.stderr.splitlines():
        if "#include <...> search starts here:" in line:
            in_section = True
            continue
        if in_section:
            if line.startswith("End of search list."):
                break
            cand = line.strip()
            if not cand:
                continue
            p = Path(cand).resolve()
            if p.exists() and p not in includes:
                includes.append(p)
    if not includes:
        raise RuntimeError(f"未能从 {compiler} 输出中解析出任何系统头路径")
    return includes


def parse_uvprojx(
    uvprojx_path: Path, target_name: str | None = None
) -> dict:
    """解析 Keil .uvprojx 工程目标、宏、包含路径及源文件（含组/文件级覆盖）。"""
    tree = ET.parse(uvprojx_path)
    proj_root = tree.getroot()
    targets = proj_root.findall(".//Targets/Target")
    if not targets:
        targets = proj_root.findall(".//Target")
    if not targets:
        raise ValueError(f"未在 {uvprojx_path} 中找到任何 Target 节点")

    selected_target = None
    available_names = [t.findtext("TargetName") or "" for t in targets]
    if target_name:
        for t in targets:
            if (t.findtext("TargetName") or "") == target_name:
                selected_target = t
                break
        if selected_target is None:
            raise ValueError(
                f"未找到目标 '{target_name}'，可用目标: {', '.join(available_names)}"
            )
    else:
        selected_target = targets[0]

    proj_dir = uvprojx_path.parent
    t_name = selected_target.findtext("TargetName") or "Default"
    device = selected_target.findtext(".//TargetOption/TargetCommonOption/Device") or ""
    cpu_raw = selected_target.findtext(".//TargetOption/TargetCommonOption/Cpu") or ""
    cpu = parse_cpu_flag(cpu_raw)
    uac6 = (selected_target.findtext(".//TargetOption/TargetCommonOption/uAC6") or "0").strip()

    cads = selected_target.find(".//TargetArmAds/Cads")
    u_c99 = (cads.findtext("uC99") if cads is not None else "1") or "0"
    u_gnu = (cads.findtext("uGnu") if cads is not None else "0") or "0"

    base_defines = split_keil_defines(
        cads.findtext("VariousControls/Define") if cads is not None else ""
    )
    base_undefines = split_keil_defines(
        cads.findtext("VariousControls/Undefine") if cads is not None else ""
    )
    raw_base_includes = split_keil_list(
        cads.findtext("VariousControls/IncludePath") if cads is not None else "", ";"
    )

    base_includes: list[Path] = []
    missing_includes: list[str] = []
    for inc in raw_base_includes:
        resolved = (proj_dir / inc).resolve()
        if resolved.exists():
            if resolved not in base_includes:
                base_includes.append(resolved)
        else:
            missing_includes.append(f"{inc} -> {resolved}")

    sources: list[dict] = []
    missing_sources: list[str] = []
    excluded_sources: list[str] = []

    for grp in selected_target.findall(".//Groups/Group"):
        grp_in_build = (grp.findtext("GroupOption/CommonProperty/IncludeInBuild") or "1").strip()
        if grp_in_build == "0":
            for f in grp.findall(".//Files/File"):
                fp = f.findtext("FilePath") or ""
                if fp:
                    excluded_sources.append(fp)
            continue

        grp_cads = grp.find("GroupOption/GroupArmAds/Cads/VariousControls")
        grp_defines = split_keil_defines(
            grp_cads.findtext("Define") if grp_cads is not None else ""
        )
        grp_undefines = split_keil_defines(
            grp_cads.findtext("Undefine") if grp_cads is not None else ""
        )
        grp_includes = [
            (proj_dir / inc).resolve()
            for inc in split_keil_list(
                grp_cads.findtext("IncludePath") if grp_cads is not None else "", ";"
            )
            if (proj_dir / inc).resolve().exists()
        ]

        for f in grp.findall(".//Files/File"):
            ft = (f.findtext("FileType") or "").strip()
            fp = (f.findtext("FilePath") or "").strip()
            if ft not in ("1", "8") or not fp:
                continue

            file_in_build = (f.findtext("FileOption/CommonProperty/IncludeInBuild") or "1").strip()
            if file_in_build == "0":
                excluded_sources.append(fp)
                continue

            full_p = (proj_dir / fp).resolve()
            if not full_p.exists():
                missing_sources.append(f"{fp} -> {full_p}")
                continue

            file_cads = f.find("FileOption/FileArmAds/Cads/VariousControls")
            file_defines = split_keil_defines(
                file_cads.findtext("Define") if file_cads is not None else ""
            )
            file_undefines = split_keil_defines(
                file_cads.findtext("Undefine") if file_cads is not None else ""
            )
            file_includes = [
                (proj_dir / inc).resolve()
                for inc in split_keil_list(
                    file_cads.findtext("IncludePath") if file_cads is not None else "", ";"
                )
                if (proj_dir / inc).resolve().exists()
            ]

            sources.append(
                {
                    "path": full_p,
                    "lang": "c++" if ft == "8" else "c",
                    "extra_defines": grp_defines + file_defines,
                    "extra_undefines": grp_undefines + file_undefines,
                    "extra_includes": grp_includes + file_includes,
                }
            )

    return {
        "target_name": t_name,
        "available_targets": available_names,
        "device": device,
        "cpu": cpu,
        "uac6": uac6,
        "u_c99": u_c99.strip() == "1",
        "u_gnu": u_gnu.strip() == "1",
        "defines": base_defines,
        "undefines": base_undefines,
        "includes": base_includes,
        "missing_includes": missing_includes,
        "sources": sources,
        "missing_sources": missing_sources,
        "excluded_sources": excluded_sources,
    }


def load_manifest(root_dir: Path) -> dict:
    """加载本地修复状态清单。"""
    manifest_path = root_dir / MANIFEST_REL
    if not manifest_path.exists():
        return {"version": 1, "files": {}}
    return json.loads(manifest_path.read_text(encoding="utf-8"))


def save_manifest(root_dir: Path, manifest: dict) -> None:
    """保存本地修复状态清单。"""
    manifest_path = root_dir / MANIFEST_REL
    manifest_path.parent.mkdir(parents=True, exist_ok=True)
    manifest_path.write_text(
        json.dumps(manifest, indent=2, ensure_ascii=False) + "\n",
        encoding="utf-8",
    )


def apply_managed_file(
    root_dir: Path,
    rel_path: Path,
    new_bytes: bytes,
    manifest: dict,
    dry_run: bool,
) -> str:
    """以幂等、带备份的方式写入受管文件，返回状态字符串。"""
    abs_path = root_dir / rel_path
    key = rel_path.as_posix()
    new_hash = sha256_bytes(new_bytes)

    if abs_path.exists():
        old_bytes = abs_path.read_bytes()
        if old_bytes == new_bytes:
            # 确保 manifest 记录最新哈希
            if key in manifest["files"]:
                manifest["files"][key]["generated_sha256"] = new_hash
            return "unchanged"

        if dry_run:
            return "would_update"

        # 仅在首次接管已有文件时创建原始备份
        if key not in manifest["files"]:
            backup_dir = root_dir / BACKUP_DIR_REL
            backup_dir.mkdir(parents=True, exist_ok=True)
            backup_name = key.replace("/", "__") + ".bak"
            backup_path = backup_dir / backup_name
            shutil.copy2(abs_path, backup_path)
            manifest["files"][key] = {
                "existed": True,
                "backup": (BACKUP_DIR_REL / backup_name).as_posix(),
                "original_sha256": sha256_bytes(old_bytes),
                "generated_sha256": new_hash,
            }
        else:
            manifest["files"][key]["generated_sha256"] = new_hash

        abs_path.parent.mkdir(parents=True, exist_ok=True)
        abs_path.write_bytes(new_bytes)
        return "updated"

    if dry_run:
        return "would_create"

    abs_path.parent.mkdir(parents=True, exist_ok=True)
    abs_path.write_bytes(new_bytes)
    manifest["files"][key] = {
        "existed": False,
        "backup": None,
        "original_sha256": None,
        "generated_sha256": new_hash,
    }
    return "created"


def restore_all(root_dir: Path, dry_run: bool, force: bool) -> int:
    """按 manifest 安全回滚所有由脚本创建或修改的文件。"""
    manifest_path = root_dir / MANIFEST_REL
    if not manifest_path.exists():
        print("[提示] 未找到修复记录清单，无需恢复。")
        return 0

    manifest = load_manifest(root_dir)
    files_map = manifest.get("files", {})
    if not files_map:
        print("[提示] 修复记录清单为空。")
        return 0

    # 先校验所有文件是否被用户手动编辑过
    conflicts: list[str] = []
    for rel_key, meta in files_map.items():
        abs_path = root_dir / rel_key
        if abs_path.exists():
            current_hash = sha256_bytes(abs_path.read_bytes())
            if current_hash != meta.get("generated_sha256"):
                conflicts.append(rel_key)

    if conflicts and not force:
        print("[中止] 检测到以下文件在脚本生成后被手动修改，为防丢失已拒绝恢复：", file=sys.stderr)
        for item in conflicts:
            print(f"  - {item}", file=sys.stderr)
        print("如确认放弃手动修改并强制回滚，请追加 --force 参数。", file=sys.stderr)
        return 2

    for rel_key, meta in list(files_map.items()):
        abs_path = root_dir / rel_key
        if meta.get("existed"):
            bak_rel = meta.get("backup")
            bak_path = root_dir / bak_rel if bak_rel else None
            if bak_path and bak_path.exists():
                print(f"[恢复] {bak_rel} -> {rel_key}")
                if not dry_run:
                    abs_path.parent.mkdir(parents=True, exist_ok=True)
                    shutil.copy2(bak_path, abs_path)
                    bak_path.unlink()
            else:
                print(f"[警告] 缺少备份文件 {bak_rel}，跳过恢复 {rel_key}")
        else:
            if abs_path.exists():
                print(f"[删除新生成文件] {rel_key}")
                if not dry_run:
                    abs_path.unlink()

    if not dry_run:
        backup_dir = root_dir / BACKUP_DIR_REL
        if backup_dir.exists() and not any(backup_dir.iterdir()):
            backup_dir.rmdir()
        manifest_path.unlink(missing_ok=True)
        print("[完成] 已恢复至脚本运行前状态。")
    else:
        print("[预览模式] 以上为恢复计划，未修改磁盘。")
    return 0


def merge_vscode_settings(
    settings_path: Path, compiler: Path
) -> tuple[bytes, bool]:
    """合并更新 .vscode/settings.json，仅维护 clangd.arguments，保留其他设置。"""
    had_comments = False
    settings_data: dict = {}

    if settings_path.exists():
        raw_text = settings_path.read_text(encoding="utf-8")
        if raw_text.strip():
            cleaned, had_comments = strip_jsonc(raw_text)
            parsed = json.loads(cleaned)
            if not isinstance(parsed, dict):
                raise ValueError(f"{settings_path} 根元素必须是 JSON 对象")
            settings_data = parsed

    existing_args = settings_data.get("clangd.arguments", [])
    if not isinstance(existing_args, list):
        existing_args = []

    # 仅保留非本脚本托管的已有参数，避免重复叠加
    managed_prefixes = (
        "--background-index",
        "--query-driver=",
        "--header-insertion=",
    )
    preserved_args = [
        arg for arg in existing_args
        if isinstance(arg, str) and not arg.startswith(managed_prefixes)
    ]

    desired_args = [
        "--background-index",
        f"--query-driver={compiler.as_posix()}",
        "--header-insertion=never",
    ]
    settings_data["clangd.arguments"] = desired_args + preserved_args

    rendered = json.dumps(settings_data, indent=4, ensure_ascii=False) + "\n"
    return rendered.encode("utf-8"), had_comments


def build_clangd_config(project_info: dict) -> bytes:
    """生成项目根目录 .clangd 片段，指向本地 compile_commands.json。"""
    lines = [
        "# 本地 clangd 项目配置（由 .vscode/generate_navigation.py 自动生成）",
        f"# Keil 目标: {project_info['target_name']} | 芯片: {project_info['device']} | 内核: {project_info['cpu']}",
        "CompileFlags:",
        "  CompilationDatabase: .",
        "  Add:",
        "    - -Wno-unknown-attributes",
        "    - -Wno-unused-parameter",
        "    - -Wno-missing-declarations",
        "Diagnostics:",
        "  Suppress:",
        "    - unused-includes",
    ]
    return ("\n".join(lines) + "\n").encode("utf-8")


def build_compile_commands(
    root_dir: Path,
    project_info: dict,
    compiler: Path,
    sys_includes: list[Path],
    compat_defines: list[str],
    post_sys_includes: list[Path],
) -> bytes:
    """生成仅用于编辑器解析的 compile_commands.json。"""
    c_std = "-std=gnu99" if (project_info["u_c99"] or project_info["u_gnu"]) else "-std=gnu90"
    entries: list[dict] = []

    for src in project_info["sources"]:
        src_path: Path = src["path"]
        # 注意：不在此处传入 clang 专属的 --target=，以免 clangd --query-driver 调用 GCC 探测失败
        args: list[str] = [
            compiler.as_posix(),
            f"-mcpu={project_info['cpu']}",
            "-mthumb",
            "-c",
        ]
        if src["lang"] == "c":
            args.append(c_std)

        # 全局宏 + 编辑器 CMSIS 兼容宏 + 组/文件级覆盖宏
        seen_defs: set[str] = set()
        for d in project_info["defines"] + compat_defines + src["extra_defines"]:
            if d not in seen_defs:
                seen_defs.add(d)
                args.append(f"-D{d}")

        for u in project_info["undefines"] + src["extra_undefines"]:
            args.append(f"-U{u}")

        # 保持 Keil 工程原始包含顺序（组/文件级附加路径优先）
        seen_incs: set[Path] = set()
        for inc in src["extra_includes"] + project_info["includes"]:
            if inc not in seen_incs:
                seen_incs.add(inc)
                args.append(f"-I{inc.as_posix()}")

        # 显式追加嵌入式 Newlib 系统头文件目录，防止回退至宿主机 MSVC 头
        for sys_inc in sys_includes:
            args.append("-isystem")
            args.append(sys_inc.as_posix())

        # 后置 Keil ARMCLANG 兼容头目录（仅补足 arm_compat.h 等 GCC 缺失的 Keil 专有头）
        for post_inc in post_sys_includes:
            args.append("-isystem")
            args.append(post_inc.as_posix())

        args.append(src_path.as_posix())

        entries.append(
            {
                "directory": root_dir.as_posix(),
                "arguments": args,
                "file": src_path.as_posix(),
            }
        )

    return (json.dumps(entries, indent=2, ensure_ascii=False) + "\n").encode("utf-8")


def main() -> int:
    parser = argparse.ArgumentParser(
        description="解析 Keil MDK (.uvprojx) 并修复 VS Code clangd 代码导航"
    )
    parser.add_argument("--root", type=str, default=None, help="项目根目录（默认由脚本位置推导）")
    parser.add_argument("--uvprojx", type=str, default=None, help="Keil .uvprojx 路径")
    parser.add_argument("--target", type=str, default=None, help="Keil Target 名称（默认首个）")
    parser.add_argument(
        "--compiler",
        type=str,
        default=None,
        help="用于编辑器系统头查询的 arm-none-eabi-gcc 路径（默认从 PATH 自动查找）",
    )
    parser.add_argument(
        "--keil-root",
        type=str,
        default=None,
        help="Keil 安装根目录（仅在项目缺少 cmsis_gcc.h 时用于定位 arm_compat.h）",
    )
    parser.add_argument("--dry-run", action="store_true", help="仅预览变更，不写入磁盘")
    parser.add_argument("--restore", action="store_true", help="从备份安全回滚配置")
    parser.add_argument("--force", action="store_true", help="配合 --restore 强制覆盖已手动修改的文件")

    args = parser.parse_args()

    if args.root:
        root_dir = Path(args.root).expanduser().resolve()
    else:
        script_dir = Path(__file__).resolve().parent
        root_dir = script_dir.parent if script_dir.name in (".vscode", "scripts") else script_dir

    if not root_dir.exists():
        print(f"[错误] 项目根目录不存在: {root_dir}", file=sys.stderr)
        return 1

    if args.restore:
        return restore_all(root_dir, dry_run=args.dry_run, force=args.force)

    try:
        uvprojx_path = find_uvprojx(root_dir, args.uvprojx)
        compiler = find_arm_gcc(args.compiler)
        project_info = parse_uvprojx(uvprojx_path, args.target)
        sys_includes = query_gcc_system_includes(compiler, project_info["cpu"])
    except Exception as exc:
        print(f"[错误] {exc}", file=sys.stderr)
        return 1

    compat_defines: list[str] = []
    post_sys_includes: list[Path] = []
    if needs_armclang_cmsis_compat(project_info["includes"]):
        keil_inc = find_keil_armclang_include(args.keil_root)
        if not keil_inc:
            print(
                "[错误] 项目 CMSIS 目录缺少 cmsis_gcc.h，需要 Keil ARMCLANG include 中的 arm_compat.h，"
                "但未自动找到 Keil 安装路径。请通过 --keil-root 指定。",
                file=sys.stderr,
            )
            return 1
        compat_defines.append("__ARMCC_VERSION=6010050")
        post_sys_includes.append(keil_inc)

    keil_compiler_label = "ARM Compiler 6 (armclang)" if project_info["uac6"] == "1" else "ARM Compiler 5 (ARMCC)"
    print(f"[项目根目录] {root_dir}")
    print(f"[Keil 工程]  {uvprojx_path}")
    print(f"[活动目标]   {project_info['target_name']} (Device={project_info['device']}, CPU={project_info['cpu']}, Keil={keil_compiler_label})")
    print(f"[解析工具链] {compiler} (仅用于编辑器系统头与语法解析，不改变 Keil 构建)")
    if post_sys_includes:
        print(f"[CMSIS 兼容] 检测到项目缺少 cmsis_gcc.h，已启用 __ARMCC_VERSION=6010050 + 后置 {post_sys_includes[0]}")
    print(f"[统计]       源文件 {len(project_info['sources'])} 个，工程头目录 {len(project_info['includes'])} 个，系统头目录 {len(sys_includes)} 个")

    if project_info["missing_includes"]:
        print("[警告] 以下 Keil IncludePath 目录不存在（已跳过，未编造）：")
        for item in project_info["missing_includes"]:
            print(f"  - {item}")
    if project_info["missing_sources"]:
        print("[警告] 以下 Keil 源文件不存在（已跳过）：")
        for item in project_info["missing_sources"]:
            print(f"  - {item}")
    if project_info["excluded_sources"]:
        print(f"[信息] 已排除 IncludeInBuild=0 的文件 {len(project_info['excluded_sources'])} 个")

    compile_commands_bytes = build_compile_commands(
        root_dir, project_info, compiler, sys_includes, compat_defines, post_sys_includes
    )
    clangd_bytes = build_clangd_config(project_info)
    settings_bytes, had_jsonc_comments = merge_vscode_settings(
        root_dir / ".vscode" / "settings.json", compiler
    )
    if had_jsonc_comments:
        print("[提示] 原 .vscode/settings.json 含有 JSONC 注释或尾逗号，原始字节已保留在备份中。")

    manifest = load_manifest(root_dir)
    results = [
        ("compile_commands.json", apply_managed_file(root_dir, Path("compile_commands.json"), compile_commands_bytes, manifest, args.dry_run)),
        (".clangd", apply_managed_file(root_dir, Path(".clangd"), clangd_bytes, manifest, args.dry_run)),
        (".vscode/settings.json", apply_managed_file(root_dir, Path(".vscode/settings.json"), settings_bytes, manifest, args.dry_run)),
    ]

    for rel, status in results:
        print(f"[{status}] {rel}")

    if not args.dry_run:
        save_manifest(root_dir, manifest)
        print("[完成] 已更新项目本地 clangd 导航配置。请在 VS Code 中执行 'clangd: Restart language server'。")
    else:
        print("[预览模式] 未写入任何文件。")

    return 0


if __name__ == "__main__":
    sys.exit(main())
