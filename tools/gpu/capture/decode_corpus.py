import sys, os, struct
sys.path.insert(0, sys.argv[1])
from freepvr_twin import freeusc_isa as isa
corpus = sys.argv[2]
for name in sorted(os.listdir(corpus)):
    f = os.path.join(corpus, name, 'kick0_in_e0000ac000.bin')
    if not os.path.exists(f): continue
    d = open(f, 'rb').read()[0x5d00:0x5d00+0x100]
    words = list(struct.unpack('<64I', d))
    end = next(i for i, w in enumerate(words) if (w & 0xFFFFF3FF) == 0x8000031C)
    words = words[:end+1]
    insts, errs = isa.decode_stream(words)
    print(f"== {name}: {len(words)} words, {len(insts)} instructions, errors {errs}")
    for ins in insts:
        print("   ", ins)
