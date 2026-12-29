import re, sys
s = re.sub(r'//[^\n]*', '', open(sys.argv[1], encoding='utf-8').read())
out, names = [], []
for ret, name, params in re.findall(r'VKAPI_ATTR\s+([\w\s*]+?)\s*VKAPI_CALL\s+(vk\w+)\(([^;]*)\);', s):
    if name in names: continue
    ps = [] if params.strip() == 'void' else [' '.join(p.split()) for p in params.split(',')]
    args = ['NULL' if 'VkAllocationCallbacks' in p else re.search(r'(\w+)(\[\w*\])*$', p).group(1) for p in ps]
    names.append(name)
    out.append(f'static PFN_{name} r_{name}; static {ret} VKAPI_CALL x_{name}({", ".join(ps) or "void"}) '
               f'{{ os_thread_init(); {"" if ret == "void" else "return "}r_{name}({", ".join(args)}); }}')
assert len(names) > 500, len(names)
out.append('static const struct { const char *name; void **real; void *ours; } x64calls[] = {')
out += [f'    {{ "{n}", (void **)&r_{n}, (void *)x_{n} }},' for n in sorted(names)] + ['};']
open(sys.argv[2], 'w').write('\n'.join(out) + '\n')
print(len(names), 'calls')
