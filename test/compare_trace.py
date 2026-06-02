import sys

def open_file_with_fallback(filename):
    """尝试用 UTF-8 打开文件，失败则用 GBK 打开。"""
    try:
        return open(filename, 'r', encoding='gbk')
    except UnicodeDecodeError:
        return open(filename, 'r', encoding='utf-8')

def normalize_line(line: str) -> str:
    """移除行中分号及之后的内容，并去除末尾换行符和空白字符。"""
    semicolon_pos = line.find(';')
    if semicolon_pos != -1:
        line = line[:semicolon_pos]
    return line.rstrip('\n\r').rstrip()

def compare_files(file1: str, file2: str) -> bool:
    """比较两个文件，忽略每行中分号后的内容。返回 True 如果相同，否则 False。"""
    with open_file_with_fallback(file1) as f1, open_file_with_fallback(file2) as f2:
        lines1 = f1.readlines()
        lines2 = f2.readlines()
    
    if len(lines1) != len(lines2):
        print(f"文件行数不同: {file1} 有 {len(lines1)} 行, {file2} 有 {len(lines2)} 行")
        return False
    
    diff_count = 0
    for idx, (l1, l2) in enumerate(zip(lines1, lines2), start=1):
        norm1 = normalize_line(l1)
        norm2 = normalize_line(l2)
        if norm1 != norm2:
            print(f"第 {idx} 行不同:")
            print(f"  {file1}: {norm1[:80]}{'...' if len(norm1)>80 else ''}")
            print(f"  {file2}: {norm2[:80]}{'...' if len(norm2)>80 else ''}")
            diff_count += 1
            if diff_count >= 10:
                print("... 更多差异省略")
                break
    
    if diff_count == 0:
        print("Success: 两个文件内容相同（忽略分号及之后的部分）")
        return True
    else:
        print(f"共发现 {diff_count} 处差异")
        return False

if __name__ == "__main__":
    if len(sys.argv) != 3:
        print("用法: python compare_trace.py <文件1> <文件2>")
        sys.exit(1)
    
    compare_files(sys.argv[1], sys.argv[2])