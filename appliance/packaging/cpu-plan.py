"""Launch cooperating Linux jobs on selected logical CPUs without changing host settings."""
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


def select(front, back, role, allowed, batch=False):
    fg, bg = parse(front), parse(back)
    if batch and role != 'background':
        raise ValueError('batch scheduling is only for background jobs')
    if fg & bg and not batch:
        raise ValueError('foreground and background overlap')
    if not (fg | bg) <= allowed:
        raise ValueError('CPU outside current affinity')
    return {'foreground': fg, 'background': bg}[role]


if __name__ == '__main__':
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--foreground', required=True)
    p.add_argument('--background', required=True)
    policy = p.add_mutually_exclusive_group()
    policy.add_argument('--idle', action='store_true',
                        help='Linux SCHED_IDLE for deferrable background jobs sharing foreground CPUs')
    policy.add_argument('--batch', action='store_true',
                   help='allow CPU overlap for a lower-priority background job')
    p.add_argument('role', choices=['foreground','background'])
    p.add_argument('command', nargs=argparse.REMAINDER)
    args = p.parse_args()
    if not args.command:
        p.error('missing command')
    try:
        mask = select(args.foreground,args.background,args.role,os.sched_getaffinity(0),args.batch or args.idle)
        os.sched_setaffinity(0,mask)
        if os.sched_getaffinity(0)!=mask:
            p.error('affinity changed during launch')
        if args.idle:
            if os.sched_getscheduler(0) not in (os.SCHED_OTHER, os.SCHED_BATCH, os.SCHED_IDLE):
                p.error('refusing to change a real-time policy')
            os.sched_setscheduler(0, os.SCHED_IDLE, os.sched_param(0))
            if os.sched_getscheduler(0) != os.SCHED_IDLE:
                p.error('background policy changed during launch')
        elif args.batch:
            if os.sched_getscheduler(0) not in (os.SCHED_OTHER, os.SCHED_BATCH):
                p.error('expected a normal or batch process')
            os.sched_setscheduler(0, os.SCHED_BATCH, os.sched_param(0))
            if os.nice(0) < 10:
                os.nice(10 - os.nice(0))
        os.execvp(args.command[0],args.command)
    except (ValueError,OSError) as exc:
        p.error(str(exc))
