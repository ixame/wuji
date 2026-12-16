"""GPU mode transitions for the supported Wuji lab profiles."""
MODES = {'legacy500': 0x08000000, 'fixed500': 0, 'gov': 0x10}
SCANOUT = 0x80000
APPSYNC = 0x20000000


def select(flags, mode):
    gpu_mask = MODES['legacy500'] | MODES['gov']
    if (flags & ~(SCANOUT | APPSYNC | gpu_mask)) != 0x5a201ae or flags & gpu_mask == gpu_mask:
        raise ValueError('unsupported Wuji profile')
    return (flags & ~gpu_mask) | MODES[mode]
