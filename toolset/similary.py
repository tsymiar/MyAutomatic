#!/usr/bin/env python3
# -*- coding: utf-8 -*-
import os
import difflib
import argparse
import fnmatch
from colorama import Fore, init
from collections import Counter, defaultdict
import re
import json, builtins, atexit, sys

Style = None
init(autoreset=True)

COMMENT_TYPES = {
    "line": [
        re.compile(r"#.*$", re.MULTILINE),  # Python, Perl, Ruby等
        re.compile(r"//.*$", re.MULTILINE),  # C/C++/Java/JavaScript等
    ],
    "block": [
        re.compile(r"(\'\'\'(.*?)\'\'\'|\"\"\"(.*?)\"\"\")", re.DOTALL),  # Python
        re.compile(r"/\*.*?\*/", re.DOTALL),  # C/C++/Java/JavaScript等
        re.compile(r"<!--.*?-->", re.DOTALL),  # HTML/XML
    ],
}
COMMENT_PATTERNS = {
    ext: (COMMENT_TYPES["line"] + COMMENT_TYPES["block"])
    for ext in [
        ".py", ".java", ".js", ".cpp", ".c", ".rs", ".swift", ".kt", ".ts",
        ".css", ".scss", ".less", ".html", ".xml",
    ]
}
COMMENT_PATTERNS.update({".txt": [], ".md": [], ".json": [], ".yml": [], ".yaml": []})

class EmptyStyle:
    def __getattr__(self, name):
        return ""

# 参与比对的文本扩展名
_TEXT_EXTS = set(COMMENT_PATTERNS.keys()).union({
    ".txt", ".md", ".json", ".yml", ".yaml",
    ".h", ".hpp", ".cc", ".cxx", ".cmake", ".toml", ".ini", ".cfg",
    ".log", ".sh", ".bat",
})

_WHITESPACE_RE = re.compile(r"\s+")


def compact_code(line: str) -> str:
    """去掉空白字符：缩进与空格差异不应影响重复率"""
    return _WHITESPACE_RE.sub("", line)


def is_text_file(file_path):
    file_ext = os.path.splitext(file_path)[1].lower()
    return file_ext in _TEXT_EXTS, file_ext

def delete_initial_block_comment(source):
    """删除文件开头的块注释，支持字符串或行列表输入"""
    is_str = isinstance(source, str)
    lines = source.splitlines() if is_str else list(source)

    block_start = -1
    block_end = -1
    in_block_comment = False

    for index, line in enumerate(lines):
        if not in_block_comment:
            if line.strip().startswith('/*'):
                block_start = index
                in_block_comment = True
        else:
            if '*/' in line:
                block_end = index
                break

    if block_start != -1 and block_end != -1:
        lines = lines[:block_start] + lines[block_end + 1:]

    return "\n".join(lines) if is_str else lines

def _find_block_comment_start(line, pos, block_comments):
    """返回命中位置上的 (块注释起始符, 块注释结束符)，未命中返回 (None, None)"""
    for bs, be in block_comments:
        if line.startswith(bs, pos):
            return bs, be
    return None, None


def _has_line_comment_start(line, pos, line_comments):
    """判断从 pos 开始是否为行注释"""
    for lc in line_comments:
        if lc and line.startswith(lc, pos):
            return True
    return False


def deal_comments_by_state_machine(code, file_ext):
    """简化版状态机：处理行/块注释（可跨行），保留字符串内的注释符号；返回 (代码行列表, 原行号列表)"""
    non_code_exts = {".txt", ".md", ".json", ".yml", ".yaml"}
    if file_ext in non_code_exts:
        lines = code.splitlines() if isinstance(code, str) else list(code)
        pairs = [(compact_code(l), i) for i, l in enumerate(lines)]
        pairs = [(l, i) for l, i in pairs if l]
        return [l for l, _ in pairs], [i for _, i in pairs]

    lines = code.splitlines() if isinstance(code, str) else list(code)

    # 简化的注释规则
    comment_rules = {
        ".py": (["#"], []),
        ".java": (["//"], [("/*", "*/")]),
        ".js": (["//"], [("/*", "*/")]),
        ".c": (["//"], [("/*", "*/")]),
        ".cpp": (["//"], [("/*", "*/")]),
        ".rs": (["//"], [("/*", "*/")]),
        ".swift": (["//"], [("/*", "*/")]),
        ".kt": (["//"], [("/*", "*/")]),
        ".ts": (["//"], [("/*", "*/")]),
        ".css": ([], [("/*", "*/")]),
        ".scss": (["//"], [("/*", "*/")]),
        ".less": (["//"], [("/*", "*/")]),
        ".html": ([], [("<!--", "-->")]),
        ".xml": ([], [("<!--", "-->")]),
    }
    line_comments, block_comments = comment_rules.get(file_ext, (["//"], [("/*", "*/")]))

    in_block = False
    block_end = None
    in_string = False
    string_delim = None

    out_lines = []
    out_orig_idxs = []

    for idx, line in enumerate(lines):
        i = 0
        n = len(line)
        buf = []

        while i < n:
            # 块注释跨行
            if in_block:
                if block_end and line.startswith(block_end, i):
                    in_block = False
                    i += len(block_end)
                    continue
                i += 1
                continue

            ch = line[i]

            # 字符串内
            if in_string:
                buf.append(ch)
                if ch == "\\":
                    # 保留转义符及其后字符
                    if i + 1 < n:
                        buf.append(line[i + 1])
                        i += 2
                        continue
                elif ch == string_delim:
                    in_string = False
                    string_delim = None
                i += 1
                continue

            # 块注释起始
            bs, be = _find_block_comment_start(line, i, block_comments)
            if bs is not None:
                in_block = True
                block_end = be
                i += len(bs)
                continue

            # 行注释起始
            if _has_line_comment_start(line, i, line_comments):
                break  # 丢弃该行剩余部分

            # 字符串起始
            if ch == '"' or ch == "'":
                in_string = True
                string_delim = ch
                buf.append(ch)
                i += 1
                continue

            # 普通字符
            buf.append(ch)
            i += 1

        out_text = compact_code("".join(buf))
        if out_text:
            out_lines.append(out_text)
            out_orig_idxs.append(idx)
    return out_lines, out_orig_idxs

_STRING_PATTERNS = [
    re.compile(r"'[^'\\]*(?:\\.[^'\\]*)*'"),
    re.compile(r'"[^"\\]*(?:\\.[^"\\]*)*"'),
]


def _get_string_ranges(line):
    ranges = []
    for pattern in _STRING_PATTERNS:
        for match in pattern.finditer(line):
            ranges.append((match.start(), match.end()))
    return sorted(ranges)


def _non_string_ranges(line, string_ranges):
    if not string_ranges:
        return [(0, len(line))]
    result = []
    prev_end = 0
    for start, end in string_ranges:
        if start > prev_end:
            result.append((prev_end, start))
        prev_end = max(prev_end, end)
    if prev_end < len(line):
        result.append((prev_end, len(line)))
    return result


def _is_comment_in_non_string(line, rx, non_str_ranges):
    for match in rx.finditer(line):
        start_pos, end_pos = match.start(), match.end()
        for range_start, range_end in non_str_ranges:
            if range_start <= start_pos < end_pos <= range_end:
                return True
    return False


def _mark_comment_lines(code_lines, patterns):
    line_marker = [True] * len(code_lines)
    for idx, line in enumerate(code_lines):
        string_ranges = _get_string_ranges(line)
        non_str_ranges = _non_string_ranges(line, string_ranges)
        for rx in patterns:
            if _is_comment_in_non_string(line, rx, non_str_ranges):
                line_marker[idx] = False
                break
    return line_marker


_SINGLE_LINE_COMMENT = re.compile(r'^\s*//.*$', re.MULTILINE)


def _deal_single_line_comments(code_lines, line_marker):
    for i, line in enumerate(code_lines):
        if _SINGLE_LINE_COMMENT.match(line):
            line_marker[i] = False


def _process_block_comments(code_lines, line_marker):
    processed = []
    processed_idx = []
    in_block_comment = False
    for idx, (line, keep) in enumerate(zip(code_lines, line_marker)):
        if in_block_comment:
            if '*/' in line:
                end_pos = line.find('*/') + 2
                line = line[end_pos:].strip()
                in_block_comment = False
            else:
                continue
        if '/*' in line and '*/' not in line:
            start_pos = line.find('/*')
            line = line[:start_pos].strip()
            in_block_comment = True
        if '/*' in line and '*/' in line:
            start_pos = line.find('/*')
            end_pos = line.find('*/') + 2
            line = (line[:start_pos] + line[end_pos:]).strip()
        if keep and line.strip():
            compact = compact_code(line)
            if compact:
                processed.append(compact)
                processed_idx.append(idx)
    return processed, processed_idx


def deal_comments_by_line_marker(file_ext, code):
    """行标记算法：整行含注释即丢弃；返回 (代码行列表, 原行号下标列表)"""
    patterns = COMMENT_PATTERNS.get(file_ext, [])
    if isinstance(code, str):
        code_lines = code.splitlines()
    else:
        code_lines = list(code)

    code_lines = delete_initial_block_comment(code_lines)

    line_marker = _mark_comment_lines(code_lines, patterns)
    _deal_single_line_comments(code_lines, line_marker)
    return _process_block_comments(code_lines, line_marker)

def strip_comments(file_ext, code, fast_strip):
    """返回 (有效行列表, 每行对应的原始行号下标)"""
    if fast_strip:
        return deal_comments_by_line_marker(file_ext, code)
    return deal_comments_by_state_machine(code, file_ext)

def parse_file(file_path, fast_strip=False, cache=None):
    if cache is None:
        cache = {}
    key = (file_path, fast_strip)
    if key in cache:
        return cache[key]
    try:
        is_text, file_ext = is_text_file(file_path)
        if not is_text:
            cache[key] = ([], [], 0)
            return [], [], 0
        with open(file_path, "r", encoding="utf-8", errors="ignore") as f:
            content = f.read()
        total_lines = content.count("\n") + 1
        lines, orig_idx = strip_comments(file_ext, content, fast_strip)
        cache[key] = (lines, orig_idx, total_lines)
        return lines, orig_idx, total_lines
    except Exception as e:
        sys.stderr.write(f"{Fore.RED}文件读取错误 {os.path.basename(file_path)}: {str(e)}\n")
        cache[key] = ([], [], 0)
        return [], [], 0


def read_raw_lines(file_path):
    """原始行内容：diff 展示用"""
    try:
        with open(file_path, "r", encoding="utf-8", errors="ignore") as f:
            return f.read().splitlines()
    except Exception:
        return []

def normalize_exts(ext_values):
    """把 --ignore-ext 输入规范为带点小写扩展名列表（兼容 `.LOG` / `log` / `*.log`）"""
    normalized = []
    for value in ext_values or []:
        for item in str(value).split(","):
            ext = item.strip().lower().lstrip("*")
            if not ext:
                continue
            if not ext.startswith("."):
                ext = f".{ext}"
            if ext not in normalized:
                normalized.append(ext)
    return normalized

def normalize_paths(path_values):
    """把 --exclude 输入规范为绝对真实路径，便于前缀比较"""
    normalized = []
    for value in path_values or []:
        value = str(value).strip()
        if not value:
            continue
        real = os.path.realpath(os.path.abspath(value))
        if real not in normalized:
            normalized.append(real)
    return normalized


def is_excluded(path, exclude_paths):
    """路径命中排除表（自身或其子路径）"""
    if not exclude_paths:
        return False
    real = os.path.realpath(path)
    for excluded in exclude_paths:
        if real == excluded or real.startswith(excluded + os.sep):
            return True
    return False


def build_index(directory, ignore_dirs, ignore_files, ignore_exts=(), exclude_paths=()):
    """相对路径 -> 绝对路径；同名但不同目录的文件不会被匹配"""
    index = {}
    ignore_dirs = set(ignore_dirs)
    ignore_files = set(ignore_files)
    ignore_exts = set(normalize_exts(ignore_exts))
    exclude_paths = normalize_paths(exclude_paths)
    for root, dirs, files in os.walk(directory, True):
        # 排除目录整棵子树跳过，不再下钻
        dirs[:] = [d for d in dirs
                   if d not in ignore_dirs
                   and not is_excluded(os.path.join(root, d), exclude_paths)]
        for f in files:
            is_text, file_ext = is_text_file(f)
            if file_ext in ignore_exts:
                continue
            if not is_text:
                continue
            if any(fnmatch.fnmatch(f, pattern) for pattern in ignore_files):
                continue
            path = os.path.join(root, f)
            if is_excluded(path, exclude_paths):
                continue
            rel_path = os.path.relpath(path, directory)
            index[rel_path] = path
    return index

def generate_diff(lines1, idx1, lines2, idx2, raw1, raw2):
    """差异行用原始文件内容与真实行号"""
    differ = difflib.SequenceMatcher(None, lines1, lines2)
    diff = []
    for tag, i1, i2, j1, j2 in differ.get_opcodes():
        if tag == "equal":
            continue
        if tag in ("delete", "replace"):
            for ln in range(i1, i2):
                diff.append(f"{Fore.RED}- [{idx1[ln] + 1:04}] {raw1[idx1[ln]]}")
        if tag in ("insert", "replace"):
            for ln in range(j1, j2):
                diff.append(f"{Fore.GREEN}+ [{idx2[ln] + 1:04}] {raw2[idx2[ln]]}")
    return "\n".join(diff)

def calculate_similarity(lines1, lines2, orig1, orig2):
    # 重复行按出现次数取交集：同一行出现 3 次算 3 行重复
    common = sum((Counter(lines1) & Counter(lines2)).values())
    denominator = max(len(lines1), len(lines2)) or 1
    return {
        "ratio": common / denominator,
        "common": common,
        "orig1": orig1,
        "orig2": orig2,
        "valid1": len(lines1),
        "valid2": len(lines2),
    }

def file_compare(file1, file2, base_dir, show_diff, fast_strip=False):
    lines1, idx1, orig1 = parse_file(file1, fast_strip)
    lines2, idx2, orig2 = parse_file(file2, fast_strip)
    result = calculate_similarity(lines1, lines2, orig1, orig2)
    diff = ""
    if show_diff:
        diff = generate_diff(lines1, idx1, lines2, idx2,
                             read_raw_lines(file1), read_raw_lines(file2))
    result.update(
        {
            "diff": diff,
            "file_name": os.path.relpath(file1, base_dir),
            "path1": file1,
            "path2": file2,
            "dup": result["common"],
            "total1": result["orig1"],
            "total2": result["orig2"],
        }
    )
    return result

def dir_compare(dir1, dir2, show_diff, ignore_dirs, ignore_files, ignore_exts=(),
                exclude_paths=()):
    index1 = build_index(dir1, ignore_dirs, ignore_files, ignore_exts, exclude_paths)
    index2 = build_index(dir2, ignore_dirs, ignore_files, ignore_exts, exclude_paths)
    total = defaultdict(int)
    details = []
    unmatched = {"source": [], "target": []}

    # 按相对路径配对：同名但不同目录的文件不再互相配对
    for rel_path in sorted(index1):
        if rel_path not in index2:
            unmatched["source"].append(rel_path)
    for rel_path in sorted(index2):
        if rel_path not in index1:
            unmatched["target"].append(rel_path)

    for rel_path in sorted(set(index1) & set(index2)):
        full_path1 = index1[rel_path]
        full_path2 = index2[rel_path]
        res = file_compare(
            full_path1, full_path2, os.path.dirname(full_path1), show_diff
        )
        res["file_name"] = rel_path
        details.append(res)
        total["common"] += res["common"]
        total["valid1"] += res["valid1"]
        total["valid2"] += res["valid2"]
        total["orig1"] += res["total1"]
        total["orig2"] += res["total2"]
    denominator = max(total["valid1"], total["valid2"]) or 1
    total["ratio"] = total["common"] / denominator
    return total, details, unmatched

def print_summary(total, details, unmatched, color):
    """简化版结果显示"""
    print(f"\n{color('cyan')}=== 统计摘要 ===")
    print(f"{color('green')}▏ 匹配文件对: {len(details)} 对")
    print(f"{color('yellow')}▏ 源目录独有: {len(unmatched['source'])} 个")
    print(f"{color('yellow')}▏ 目标目录独有: {len(unmatched['target'])} 个")
    print(f"\n{color('cyan')}=== 综合分析 ===")
    print(f"{color('green')}▏ 重复总行数: {total['common']}")
    print(f"{color('magenta')}▏ 原始总行数: {total['orig1']} → 有效 {total['valid1']}")
    print(f"{color('magenta')}▏ 目标总行数: {total['orig2']} → 有效 {total['valid2']}")
    print(f"{color('yellow')}▏ 综合重复率: {total['ratio']:.2%} (基于有效行数)")

def print_detail(total, details, unmatched, show_detail, use_color=True):
    """增强版结果显示"""
    color = lambda c: getattr(Fore, c.upper()) if use_color else ""

    if not show_detail:
        print_summary(total, details, unmatched, color)
        return

    # 未匹配文件
    print(f"\n{color('cyan')}=== 未匹配文件 ===")

    if unmatched["source"]:
        print(f"\n{color('yellow')}▏ 源目录独有文件 ({len(unmatched['source'])} 个):")
        for rel_path in unmatched["source"]:
            print(f"  {color('magenta')}• {rel_path}")

    if unmatched["target"]:
        print(f"\n{color('yellow')}▏ 目标目录独有文件 ({len(unmatched['target'])} 个):")
        for rel_path in unmatched["target"]:
            print(f"  {color('magenta')}• {rel_path}")

    # 文件列表
    print(f"\n{color('cyan')}=== 匹配文件详情 ({len(details)} 个) ===")
    for info in sorted(details, key=lambda x: x["ratio"], reverse=True):
        ratio = info["ratio"]
        color_code = "GREEN" if ratio > 0.7 else "YELLOW" if ratio > 0.3 else "RED"

        line = (
            f"{color(color_code)}▏ {info['file_name']:55} "
            f"相似度: {ratio:.1%} "
            f"(原始: {info['orig1']:4}→{info['valid1']:4} | "
            f"目标: {info['orig2']:4}→{info['valid2']:4})"
        )
        print(line)

    print_summary(total, details, unmatched, color)

def parse_arguments():
    """解析命令行参数"""
    parser = argparse.ArgumentParser(description="高级代码相似性分析工具")
    parser.add_argument("source", help="源文件或目录路径")
    parser.add_argument("target", help="目标文件或目录路径")
    parser.add_argument("--diff", action="store_true", help="显示代码差异详情")
    parser.add_argument("--detail", action="store_true", help="显示文件差异详情")
    parser.add_argument(
        "--ignore-dirs",
        type=lambda x: [d.strip() for d in x.split(",") if d.strip()],
        default=[],
        help="要忽略的目录列表（多个目录用逗号分隔），如：--ignore-dirs venv,modules",
    )
    parser.add_argument(
        "--ignore-files",
        type=lambda x: [f.strip() for f in x.split(",") if f.strip()],
        default=[],
        help="要忽略的文件模式列表（多个模式用逗号分隔），如：--ignore-files *.tmp,*.bak",
    )
    parser.add_argument(
        "--ignore-ext",
        dest="ignore_ext",
        action="append",
        default=[],
        help="要忽略的扩展名列表（可重复指定，也可用逗号分隔），如：--ignore-ext=.log --ignore-ext=.tmp,.bak",
    )
    parser.add_argument(
        "--exclude",
        dest="exclude",
        action="append",
        default=[],
        help="要排除的目录或文件路径（可重复指定），整棵子树跳过",
    )
    parser.add_argument(
        "--fast-strip",
        dest="fast_strip",
        action="store_true",
        help="用行标记算法剥注释（更快，但整行含注释即丢弃）",
    )
    parser.add_argument("--no-color", action="store_true", help="禁用颜色输出")
    parser.add_argument("--json", action="store_true", help="按json格式打印")

    args = parser.parse_args()

    # 清洗忽略目录/模式中的空值，扩展名规范为带点小写
    args.ignore_dirs = [d.strip() for d in args.ignore_dirs if d.strip()]
    args.ignore_files = [f.strip() for f in args.ignore_files if f.strip()]
    args.ignore_ext = normalize_exts(args.ignore_ext)
    args.exclude = normalize_paths(args.exclude)

    return args

def _round_ratio_val(r):
    try:
        return round(float(r) * 100, 3)
    except Exception:
        return r


def _normalize_ratio(info):
    """把 0-1 的 ratio 转成百分比并保留 3 位小数"""
    if 'ratio' in info:
        info['ratio'] = _round_ratio_val(info['ratio'])


def _normalize_details(details):
    for info in details:
        _normalize_ratio(info)
    return details


def _on_json_output_exit():
    _orig_file_compare = globals().get('file_compare')
    _orig_dir_compare = globals().get('dir_compare')
    _orig_print = builtins.print
    _json_store = {'type': None, 'data': None}

    def _wrap_file_compare(file1, file2, base_dir, show_diff, fast_strip=False):
        res = _orig_file_compare(file1, file2, base_dir, show_diff, fast_strip)
        # 目录模式 details 复用同一个 dict
        data = dict(res)
        if 'ratio' in data:
            data['ratio'] = _round_ratio_val(data['ratio'])
        _json_store['type'] = 'file'
        _json_store['data'] = data
        return res

    def _wrap_dir_compare(dir1, dir2, show_diff, ignore_dirs, ignore_files,
                          ignore_exts=(), exclude_paths=()):
        res = _orig_dir_compare(dir1, dir2, show_diff, ignore_dirs, ignore_files,
                                ignore_exts, exclude_paths)
        _json_store['type'] = 'dir'
        total, details, unmatched = res

        if 'ratio' in total:
            total['ratio'] = _round_ratio_val(total['ratio'])
        details = _normalize_details(details)

        _json_store['data'] = {'total': total, 'details': details, 'unmatched': unmatched}
        return res

    globals()['file_compare'] = _wrap_file_compare
    globals()['dir_compare'] = _wrap_dir_compare

    def _noop_print(*a, **kw): pass
    builtins.print = _noop_print

    def _print_json_at_exit():
        builtins.print = _orig_print
        data = _json_store['data'] if _json_store['type'] else {}
        _orig_print(json.dumps(data, ensure_ascii=False, indent=2))

    atexit.register(_print_json_at_exit)

def main():
    args = parse_arguments()

    try:
        _fore = EmptyStyle() if args.no_color else Fore
        # 统一颜色处理函数
        color = lambda c: getattr(_fore, c.upper()) if not args.no_color else ""

        if args.json:
            _on_json_output_exit()

        # 文件对比模式
        if os.path.isfile(args.source) and os.path.isfile(args.target):
            result = file_compare(
                args.source, args.target, os.path.dirname(args.source), args.diff,
                args.fast_strip
            )

            if args.diff and result["diff"]:
                print(f"\n{color('cyan')}=== 差异对比 ===")
                print(result["diff"])

            print(f"\n{color('cyan')}=== 文件分析 ===")
            print(f"{color('yellow')}▏ 重复率: {result['ratio']:.2%}")
            print(
                f"{color('magenta')}▏ 重复行数: {result['dup']} "
                f"(源: {result['total1']} | 目标: {result['total2']})"
            )

        # 目录对比模式
        elif os.path.isdir(args.source) and os.path.isdir(args.target):
            total, details, unmatched = dir_compare(  # 接收返回值
                args.source,
                args.target,
                args.diff,
                args.ignore_dirs,
                args.ignore_files,
                args.ignore_ext,
                args.exclude,
            )
            if args.diff:
                print(f"\n{color('cyan')}=== 差异详情 ===")
                for file_info in details:
                    if file_info["diff"]:
                        print(f"\n{color('cyan')}--- {file_info['file_name']} ---")
                        print(file_info["diff"])

            # 传递 unmatched 参数
            print_detail(total, details, unmatched, args.detail, not args.no_color)

        else:
            sys.stderr.write(f"{Fore.RED}错误：需要两个文件或两个目录\n")

    except KeyboardInterrupt:
        sys.stderr.write(f"\n{Fore.RED}操作已中止\n")
    except Exception as e:
        sys.stderr.write(f"{Fore.RED}错误: {str(e)}\n")


if __name__ == "__main__":
    main()
