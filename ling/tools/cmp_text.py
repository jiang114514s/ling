#!/usr/bin/env python3
"""cmp_text.py — 逐条比较两个产物的 text 段。

    cmp_text.py <A> <B> [跳过前 N 条]

自举编译器与宿主编译器编同一份源码，入口桩必然不同（自举那版把
bl main / mov x8,#93 / svc 写死在前三条，宿主那版还会带上库函数），
但**被编译的那个函数体**应当逐条一致 —— 这比「跑起来看退出码」更严：
退出码相同可能只是碰巧。

用法：比较时通常跳过开头 3 条（入口桩）。
"""
import sys


def text(p):
    d = open(p, 'rb').read()[4096:]          # ELF：text 段从 4096 开始
    return [int.from_bytes(d[i:i+4], 'little') for i in range(0, len(d) - 3, 4)]


def main():
    a = text(sys.argv[1])
    b = text(sys.argv[2])
    skip = int(sys.argv[3]) if len(sys.argv) > 3 else 0
    a, b = a[skip:], b[skip:]
    if a == b:
        print(f"      相同：{len(a)} 条指令")
        return 0
    print(f"      不同：自举 {len(a)} 条，宿主 {len(b)} 条")
    for i in range(min(len(a), len(b))):
        if a[i] != b[i]:
            print(f"      第 {i} 条起分叉（已跳过前 {skip} 条）")
            print(f"        自举 0x{a[i]:08X}   宿主 0x{b[i]:08X}")
            ctx = range(max(0, i - 2), min(len(a), i + 3))
            for j in ctx:
                mark = ">>" if j == i else "  "
                print(f"      {mark} [{j:3d}] 自举 0x{a[j]:08X}   宿主 0x{b[j]:08X}")
            return 1
    print(f"      前 {min(len(a), len(b))} 条相同，长度不同")
    return 1


if __name__ == '__main__':
    sys.exit(main())
