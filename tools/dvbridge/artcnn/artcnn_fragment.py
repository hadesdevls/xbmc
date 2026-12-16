#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 Hades
"""ArtCNN's luma doublers (Artoriuz/ArtCNN, MIT) redrawn as fragment passes, for the OpenGL ES backend of libplacebo,
which gives no compute shaders (src/opengl/gpu.c: GL_ARB_compute_shader only from desktop OpenGL 4.3).

ArtCNN publishes its GLSL shaders as compute passes: each invocation reads a block of the previous layer into shared
memory and writes all the features of one pixel, packed into a block of texels of a larger texture. This reads such a
file and writes the same network as fragment passes: one texture of 4 features per pass, at the size of the luma, with
the same weights, the same biases and every sum in the same order; the zeros outside the picture are explicit (the
padding the network was trained with), where the compute passes leave them to the driver. Nothing of the original is
run: it is read as text, and each line it takes is checked against the form it must have.

usage: artcnn_fragment.py <ArtCNN_*.glsl (compute, as published)> <out.glsl> <prefix of the textures>
"""
import re
import sys

DIRECTIVE = re.compile(r'^//!(\w+)\s*(.*)$')
BIAS = re.compile(r'^\s*V4 result(\d+) = V4\(([^()]*)\);\s*$')
TERM = re.compile(r'^\s*result(\d+) \+= ((?:V4|M4)\([^()]*\)) \* inp_(\d+)_(\d+)_(\d+);\s*$')
INP_DECL = re.compile(r'^\s*const (?:F|V4) inp_(\d+)_(\d+)_(\d+) = inp\[(\d+)\]\[local_xy\.y \+ (\d+)\]\[local_xy\.x \+ (\d+)\];\s*$')
STORE = re.compile(r'^\s*imageStore\(out_image, output_base \+ ivec2\((\d+), (\d+)\), (max\()?result(\d+)(, V4\(0\.0\)\))?\);\s*$')
LOAD = re.compile(r'^\s*inp\[(\d+)\]\[y\]\[x\] = (?:F|V4)\((.*)\);\s*$')
FETCH = re.compile(r'(\w+)_mul \* texelFetch\(\1_raw, input_base \+ ivec2\((\d+), (\d+)\), 0\)(\.x)?')
OUT_BASE = re.compile(r'^\s*const ivec2 output_base = ivec2\(gl_GlobalInvocationID\) \* ivec2\((\d+), (\d+)\);\s*$')
IN_BASE = re.compile(r'^\s*const ivec2 input_base = \(base \+ ivec2\(x,y\) - offset\) \* ivec2\((\d+), (\d+)\);\s*$')


def fail(msg):
    sys.exit('artcnn_fragment: ' + msg)


def split_passes(text):
    lines = text.split('\n')
    head, passes, cur = [], [], None
    for line in lines:
        if line.startswith('//!DESC'):
            cur = {'dirs': [], 'body': []}
            passes.append(cur)
        if cur is None:
            head.append(line)
            continue
        m = DIRECTIVE.match(line)
        if m and not cur['body']:
            cur['dirs'].append((m.group(1), m.group(2)))
        else:
            cur['body'].append(line)
    return head, passes


def directive(p, name, many=False):
    v = [a for k, a in p['dirs'] if k == name]
    if many:
        return v
    if len(v) != 1:
        fail('pass %s: %d //!%s' % (directive(p, 'DESC') if name != 'DESC' else '?', len(v), name))
    return v[0]


def parse_conv(p):
    """A convolution pass: its inputs (group -> list of (texture, block x, block y)), its terms, biases and stores."""
    desc = directive(p, 'DESC')
    biases, terms, stores, loads, decls = {}, {}, {}, {}, {}
    out_block = in_block = None
    known = 0
    for line in p['body']:
        m = BIAS.match(line)
        if m:
            biases[int(m.group(1))] = m.group(2)
            known += 1
            continue
        m = TERM.match(line)
        if m:
            k, w, c, x, y = m.group(1), m.group(2), m.group(3), m.group(4), m.group(5)
            terms.setdefault(int(k), []).append((w, int(c), int(x), int(y)))
            known += 1
            continue
        m = INP_DECL.match(line)
        if m:
            c, x, y, c2, yy, xx = (int(g) for g in m.groups())
            if (c, x, y) != (c2, xx, yy):
                fail('%s: input %s named for another place' % (desc, line.strip()))
            decls[(c, x, y)] = True
            known += 1
            continue
        m = STORE.match(line)
        if m:
            bx, by, relu1, k, relu2 = m.groups()
            if bool(relu1) != bool(relu2):
                fail('%s: store %s' % (desc, line.strip()))
            stores[int(k)] = (int(bx), int(by), bool(relu1))
            known += 1
            continue
        m = LOAD.match(line)
        if m:
            g, expr = int(m.group(1)), m.group(2)
            parts, depth, cur = [], 0, ''
            i = 0
            while i < len(expr):
                ch = expr[i]
                if ch == '(':
                    depth += 1
                elif ch == ')':
                    depth -= 1
                if depth == 0 and expr.startswith(' + ', i):
                    parts.append(cur)
                    cur = ''
                    i += 3
                    continue
                cur += ch
                i += 1
            parts.append(cur)
            srcs = []
            for part in parts:
                f = FETCH.fullmatch(part)
                if not f:
                    fail('%s: load %s' % (desc, line.strip()))
                srcs.append((f.group(1), int(f.group(2)), int(f.group(3)), bool(f.group(4))))
            loads[g] = srcs
            known += 1
            continue
        m = OUT_BASE.match(line)
        if m:
            out_block = (int(m.group(1)), int(m.group(2)))
            continue
        m = IN_BASE.match(line)
        if m:
            in_block = (int(m.group(1)), int(m.group(2)))
            continue
        if re.search(r'result\d|inp_|imageStore|texelFetch', line):
            fail('%s: a line of an unknown form: %s' % (desc, line.strip()[:120]))
    if not biases or set(biases) != set(terms) or set(biases) != set(stores):
        fail('%s: results %s, terms %s, stores %s' % (desc, sorted(biases), sorted(terms), sorted(stores)))
    if out_block is None or in_block is None:
        fail('%s: no input or output block' % desc)
    ksize = 0
    for k in terms:
        for w, c, x, y in terms[k]:
            if c not in loads or (c, x, y) not in decls:
                fail('%s: term of input %d %d %d, not loaded' % (desc, c, x, y))
            ksize = max(ksize, x + 1, y + 1)
    return {'desc': desc, 'biases': biases, 'terms': terms, 'stores': stores, 'loads': loads, 'ksize': ksize,
            'out_block': out_block, 'in_block': in_block, 'known': known}


def main():
    src, dst, prefix = sys.argv[1], sys.argv[2], sys.argv[3]
    text = open(src, encoding='utf-8').read()
    head, passes = split_passes(text)
    notice = [l for l in head if l.startswith('//')]
    if not any('MIT License' in l for l in notice):
        fail('no MIT notice at the head of ' + src)
    name = directive(passes[0], 'DESC').split(' (')[0]          # "ArtCNN C4F16"
    when = directive(passes[0], 'WHEN')
    # every pass hooks LUMA and has the same condition
    for p in passes:
        if directive(p, 'HOOK') != 'LUMA' or directive(p, 'WHEN') != when:
            fail('pass %s: another hook or condition' % directive(p, 'DESC'))
    out = []
    out += notice
    out += ['',
            '// LibreELEC Hades: %s of ArtCNN (https://github.com/Artoriuz/ArtCNN, the MIT licence above), drawn as'
            % name,
            '// fragment passes for OpenGL ES, which has no compute shaders in libplacebo. Made by Hades from the',
            '// compute passes that ArtCNN publishes (%s), with tools/dvbridge/artcnn/artcnn_fragment.py:' % src.split('/')[-1],
            '// the same network, weights and biases, every sum in the same order, one texture of four features per pass',
            '// at the size of the luma, and zeros outside the picture. Changes of the original: this layout of passes.',
            '']
    # the textures each layer saves, group by group: (layer texture name in the original) -> {block offset: our name}
    saved = {}
    tex_count = 0
    layer = 0
    for p in passes:
        desc = directive(p, 'DESC')
        binds = directive(p, 'BIND', many=True)
        save = [a for k, a in p['dirs'] if k == 'SAVE']
        if desc.endswith('(Depth-To-Space)'):
            if len(binds) != 1 or binds[0] not in saved or save:
                fail('%s: inputs %s' % (desc, binds))
            groups = saved[binds[0]]
            if len(groups) != 1:
                fail('%s: %d textures in' % (desc, len(groups)))
            src_tex = list(groups.values())[0]
            body = [l for l in p['body'] if l.strip()]
            want = ['vec2 f0 = fract(%s_pos * %s_size);' % (binds[0], binds[0]), 'ivec2 i0 = ivec2(f0 * vec2(2.0));',
                    'result.x = %s_tex((vec2(0.5) - f0) * %s_pt + %s_pos)[i0.y * 2 + i0.x];' % ((binds[0],) * 3)]
            flat = '\n'.join(body)
            for w in want:
                if w not in flat:
                    fail('%s: no "%s"' % (desc, w))
            out += ['//!DESC %s (Depth-To-Space) [fragment]' % name,
                    '//!HOOK LUMA',
                    '//!BIND %s' % src_tex,
                    '//!WIDTH LUMA.w 2.0 *',
                    '//!HEIGHT LUMA.h 2.0 *',
                    '//!COMPONENTS 4',
                    '//!WHEN %s' % when,
                    '',
                    'vec4 hook() {',
                    '    vec4 result = vec4(0.0, 0.0, 0.0, 1.0);',
                    '    vec2 f0 = fract(%s_pos * %s_size);' % (src_tex, src_tex),
                    '    ivec2 i0 = ivec2(f0 * vec2(2.0));',
                    '    result.x = %s_tex((vec2(0.5) - f0) * %s_pt + %s_pos)[i0.y * 2 + i0.x];' % ((src_tex,) * 3),
                    '    return clamp(result, 0.0, 1.0);',
                    '}',
                    '']
            continue
        c = parse_conv(p)
        if len(save) != 1:
            fail('%s: saves %s' % (desc, save))
        # where each input group comes from: the texture of the original and the block offset -> our texture
        inputs = {}
        for g, srcs in c['loads'].items():
            names = []
            for tex, bx, by, scalar in srcs:
                if tex == 'LUMA':
                    if (bx, by) != (0, 0) or not scalar or c['in_block'] != (1, 1):
                        fail('%s: LUMA read at a block' % desc)
                    names.append(('LUMA', True))
                    continue
                if tex not in saved or (bx, by) not in saved[tex] or c['in_block'] != saved_block[tex]:
                    fail('%s: input %s block %d %d not saved before' % (desc, tex, bx, by))
                names.append((saved[tex][(bx, by)], False))
            inputs[g] = names
        bound = []
        for g in sorted(inputs):
            for n, _ in inputs[g]:
                if n not in bound:
                    bound.append(n)
        groups = {}
        for k in sorted(c['biases']):
            bx, by, relu = c['stores'][k]
            our = '%s_l%d_%d' % (prefix, layer, k)
            groups[(bx, by)] = our
            tex_count += 1
            lines = ['//!DESC %s (%s, features %d-%d) [fragment]' % (name, desc.split('(')[1].rstrip(')'), 4 * k,
                                                                 4 * k + 3),
                     '//!HOOK LUMA']
            lines += ['//!BIND %s' % n for n in bound]
            lines += ['//!SAVE %s' % our, '//!WIDTH LUMA.w', '//!HEIGHT LUMA.h', '//!COMPONENTS 4',
                      '//!WHEN %s' % when, '']
            first = bound[0]
            lines += ['vec4 hook() {',
                      '    ivec2 p = ivec2(floor(%s_pos * %s_size));' % (first, first)]
            used = sorted({(cc, x, y) for _, cc, x, y in c['terms'][k]})
            half = c['ksize'] // 2
            for cc, x, y in used:
                parts = []
                for n, scalar in inputs[cc]:
                    q = 'p + ivec2(%d, %d)' % (x - half, y - half)
                    if scalar:
                        parts.append('%s_mul * texelFetch(%s_raw, q, 0).x' % (n, n))
                    else:
                        parts.append('%s_mul * texelFetch(%s_raw, q, 0)' % (n, n))
                typ = 'float' if inputs[cc][0][1] else 'vec4'
                zero = '0.0' if typ == 'float' else 'vec4(0.0)'
                lines.append('    %s inp_%d_%d_%d;' % (typ, cc, x, y))
                lines.append('    {')
                lines.append('        ivec2 q = %s;' % q)
                lines.append('        inp_%d_%d_%d = all(greaterThanEqual(q, ivec2(0))) && all(lessThan(q, textureSize(%s_raw, 0)))'
                             % (cc, x, y, inputs[cc][0][0]))
                lines.append('            ? %s(%s) : %s;' % (typ, ' + '.join(parts), zero))
                lines.append('    }')
            lines.append('    vec4 result = vec4(%s);' % c['biases'][k])
            for w, cc, x, y in c['terms'][k]:
                w = w.replace('V4(', 'vec4(').replace('M4(', 'mat4(')
                lines.append('    result += %s * inp_%d_%d_%d;' % (w, cc, x, y))
            lines.append('    return %s;' % ('max(result, vec4(0.0))' if relu else 'result'))
            lines += ['}', '']
            out += lines
        saved[save[0]] = groups
        saved_block[save[0]] = c['out_block']
        layer += 1
    open(dst, 'w', encoding='utf-8').write('\n'.join(out))
    print('artcnn_fragment: %s -> %s: %d convolution layers, %d textures of 4 features' % (src, dst, layer, tex_count))


saved_block = {}
if __name__ == '__main__':
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    main()
