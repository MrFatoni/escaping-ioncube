#!/usr/bin/env python3
"""
Combine raw opcode dumps by class.
Groups .txt dump files by class, concatenates them into one file per class.
"""
import os, re, glob, sys
from collections import defaultdict

def get_class_from_file(path):
    cls = ''
    fn = ''
    source = ''
    try:
        with open(path, 'r', errors='replace') as f:
            for line in f:
                m = re.search(r'(?:Class|class)\s*:\s*(.+)', line)
                if m:
                    v = m.group(1).strip()
                    if v and v != '-':
                        cls = v
                m = re.search(r'(?:Function|function)\s*:\s*(.+)', line)
                if m:
                    v = m.group(1).strip()
                    if v and v != '-':
                        fn = v
                m = re.search(r'Source\s*:\s*(.+)', line)
                if m:
                    v = m.group(1).strip()
                    if v and v != '-':
                        source = v
    except:
        pass
    return cls, fn, source

def resolve_output(output_dir, source, cls_name):
    """
    Returns (out_dir, filename, class_short).

    Known source (/var/www/html/core/RDCore.class.php):
      -> output_dir/_var_www_html_core/RDCore.class.php.txt

    Unknown source with namespace (Profis\\MyWebSite\\builder\\ai\\AiClientMessage):
      segments = ['Profis', 'MyWebSite', 'builder', 'ai', 'AiClientMessage']
      folders  = segments[:-2]  -> Profis/MyWebSite/builder
      filename = segments[-2]   -> ai.txt
      class    = segments[-1]   -> AiClientMessage
    """
    if source and source != 'unknown':
        # Known source path
        s = source.lstrip('/')
        parts = s.rsplit('/', 1)
        if len(parts) == 2:
            dir_part = parts[0].replace('/', '_')
            file_part = parts[1]
            sub_dir = os.path.join(output_dir, f'_{dir_part}')
            filename = file_part
        else:
            sub_dir = output_dir
            filename = s.replace('/', '_')
        cls_short = cls_name.split('\\')[-1] if cls_name else 'unknown'
        return sub_dir, filename, cls_short

    # Unknown source use namespace segments
    if cls_name and '\\' in cls_name:
        segments = cls_name.split('\\')
        if len(segments) >= 2:
            folders  = segments[:-2]   # everything before last two
            filename = segments[-2]    # second-to-last = php file
            cls_short = segments[-1]   # last = class name
            sub_dir = os.path.join(output_dir, *folders) if folders else output_dir
            return sub_dir, filename, cls_short

    # Fallback: no namespace
    cls_short = cls_name.split('\\')[-1] if cls_name else 'unknown'
    return output_dir, cls_short, cls_short

def combine(opcodes_dir, output_dir):
    os.makedirs(output_dir, exist_ok=True)

    # Clean up intermediate files from previous runs
    for pattern in ('*.decoded.txt', '*.bin', '*.specs.txt', '*.inst_atrun_*', '*.res3.*'):
        for f in glob.glob(os.path.join(opcodes_dir, pattern)):
            try:
                os.remove(f)
            except:
                pass

    # Group by (source, cls_name) each unique class gets one output file
    classes  = defaultdict(list)
    runtimes = defaultdict(list)

    for txt_path in sorted(glob.glob(os.path.join(opcodes_dir, '*.txt'))):
        cls, fn, source = get_class_from_file(txt_path)
        if not cls and not fn:
            continue
        key = (source, cls)
        if fn == '(main)':
            runtimes[key].append(txt_path)
        elif cls:
            classes[key].append(txt_path)

    # Per-class files
    for (source, cls_name), files in sorted(classes.items()):
        sub_dir, filename, cls_short = resolve_output(output_dir, source, cls_name)
        ns = '\\'.join(cls_name.split('\\')[:-1]) if '\\' in cls_name else ''

        os.makedirs(sub_dir, exist_ok=True)

        lines = [f'// ARM_decoder - {cls_name}', '// ' + '='*60, '']
        if ns:
            lines.append(f'namespace {ns};')

        files.sort()
        for fpath in files:
            try:
                with open(fpath, 'r', errors='replace') as f:
                    content = f.read()
                content = re.sub(r'\n\[RESERVED\[3\]=[^\n]*\n.*?(?=\n\[|\Z)', '\n', content, flags=re.DOTALL)
                lines.append(content)
                lines.append('')
            except:
                pass

        out = os.path.join(sub_dir, f'{filename}.txt')
        # If multiple classes map to same file (e.g. same namespace file), append
        mode = 'a' if os.path.exists(out) else 'w'
        with open(out, mode) as f:
            f.write('\n'.join(lines))
        rel = os.path.relpath(out, output_dir)
        print(f'  {rel} [{cls_short}] ({len(files)} methods)')

    # Main script files
    for (source, cls_name), files in sorted(runtimes.items()):
        if not files:
            continue
        sub_dir, filename, cls_short = resolve_output(output_dir, source, cls_name or '__main__')
        os.makedirs(sub_dir, exist_ok=True)

        lines = [f'// ARM_decoder - Main: {source}', '// ' + '='*60, '']
        for fpath in files:
            try:
                with open(fpath, 'r', errors='replace') as f:
                    content = f.read()
                lines.append(content)
                lines.append('')
            except:
                pass

        out = os.path.join(sub_dir, f'{filename}.main.txt')
        with open(out, 'w') as f:
            f.write('\n'.join(lines))
        rel = os.path.relpath(out, output_dir)
        print(f'  {rel} (main script)')

    print(f'\nDone. {len(classes)} classes + {len(runtimes)} mains -> {output_dir}/')

if __name__ == '__main__':
    opcodes_dir = sys.argv[1] if len(sys.argv) > 1 else '/home/ciki/FINAL/arm_decoder_output/opcodes'
    output_dir  = sys.argv[2] if len(sys.argv) > 2 else '/home/ciki/FINAL/arm_decoder_output/combined'
    combine(opcodes_dir, output_dir)
