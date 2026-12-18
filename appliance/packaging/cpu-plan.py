"""Launch cooperating Linux jobs on disjoint logical CPUs without changing host settings."""
import argparse
import os


def parse(value):
    parts = value.split(',')
    if not all(x.isascii() and x.isdecimal() for x in parts):
        raise ValueError('expected comma-separated logical CPU numbers')
    ids = {int(x) for x in parts}
    if len(ids) != len(parts):
        raise ValueError('duplicate CPU')
    return ids


def select(front, back, role, allowed):
    fg, bg = parse(front), parse(back)
    if fg & bg:
        raise ValueError('foreground and background overlap')
    if not (fg | bg) <= allowed:
        raise ValueError('CPU outside current affinity')
    return {'foreground': fg, 'background': bg}[role]


if __name__ == '__main__':
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--foreground', required=True)
    p.add_argument('--background', required=True)
    p.add_argument('role', choices=['foreground','background'])
    p.add_argument('command', nargs=argparse.REMAINDER)
    args = p.parse_args()
    if not args.command:
        p.error('missing command')
    try:
        mask = select(args.foreground,args.background,args.role,os.sched_getaffinity(0))
        os.sched_setaffinity(0,mask)
        if os.sched_getaffinity(0)!=mask:
            p.error('affinity changed during launch')
        os.execvp(args.command[0],args.command)
    except (ValueError,OSError) as exc:
        p.error(str(exc))
