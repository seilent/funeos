import struct, sys

tab = sys.argv[1]
tags, enums, msgs, consts, feats = {}, {}, {}, {}, {}
for line in open(tab):
    f = line.split()
    if not f:
        continue
    if f[0] == 'const':
        consts[f[1]] = f[2]
    elif f[0] == 'enum':
        enums.setdefault(f[1], {})[f[3]] = int(f[2])
    elif f[0] == 'feature':
        feats[f[1]] = int(f[2])
    elif f[0] == 'msg':
        msgs[f[1]] = int(f[2], 16)
    elif f[0] == 'tag':
        tags.setdefault(f[1], {})[f[3]] = (int(f[2]), f[4], f[5].startswith('list'))
idname = {v: k for k, v in msgs.items()}
W = {'u8': 1, 'u16': 2, 'u32': 4, 'u64': 8, 'i32': 4, 'i64': 8, 'bool': 1}


def enc(scope, fields):
    out = b''
    for name, val in fields:
        if isinstance(name, int):
            num, v = name, val
        else:
            num, typ, lst = tags[scope][name]
            if typ in ('str',):
                v = val.encode()
            elif typ == 'bytes':
                v = val
            elif typ == 'bool':
                v = bytes([1 if val else 0])
            elif typ in W:
                v = (val & ((1 << (8 * W[typ])) - 1)).to_bytes(W[typ], 'little')
            elif typ in enums:
                v = bytes([enums[typ][val] if isinstance(val, str) else val])
            else:
                v = enc(typ, val)
        out += bytes([num]) + struct.pack('<H', len(v)) + v
    return out


def esc(s):
    return s.replace('\\', '\\\\').replace('\n', '\\n').replace('\t', '\\t')


def dec(scope, fields, prefix, out):
    idx = {}
    for name, val in fields:
        if isinstance(name, int):
            k = idx.get('@unknown', 0)
            idx['@unknown'] = k + 1
            out.append('%s@unknown[%d] %d' % (prefix, k, name))
            continue
        num, typ, lst = tags[scope][name]
        p = prefix + name
        if lst:
            k = idx.get(name, 0)
            idx[name] = k + 1
            p += '[%d]' % k
        if typ == 'str':
            out.append('%s %s' % (p, esc(val)))
        elif typ == 'bytes':
            out.append('%s %s' % (p, val.hex()))
        elif typ == 'bool':
            out.append('%s %s' % (p, 'true' if val else 'false'))
        elif typ in W:
            out.append('%s %d' % (p, val))
        elif typ in enums:
            out.append('%s %s' % (p, val))
        else:
            dec(typ, val, p + '.', out)


vecs = []


def vec(name, frm, sock, typ, flags, seq, fields, act='accept', raw=None):
    t = msgs.get(typ, typ) if isinstance(typ, str) else typ
    if typ == 'error':
        scope = 'error'
    elif isinstance(typ, str):
        scope = typ + ('.reply' if flags & 1 else '')
    if isinstance(fields, tuple):
        scope, fields = fields
    if raw is None:
        if flags & 2:
            scope = 'error'
        body = enc(scope, fields)
        pkt = struct.pack('<HBBH', len(body), t, flags, seq) + body
    else:
        pkt = raw
    lines = ['vec %s %s %s' % (name, frm, sock)]
    h = pkt.hex()
    for i in range(0, len(h), 128):
        lines.append('hex %s %s' % (name, h[i:i + 128]))
    if act == 'accept' or act == 'skip':
        tn = idname.get(t, '0x%02x' % t)
        lines += ['dec %s len %d' % (name, len(pkt) - 6), 'dec %s type %s' % (name, tn),
                  'dec %s flags 0x%02x' % (name, flags), 'dec %s seq %d' % (name, seq)]
        if act == 'accept':
            out = []
            dec(scope, fields, 'body.', out)
            lines += ['dec %s %s' % (name, o) for o in out]
    lines.append('act %s %s' % (name, act))
    vecs.append('\n'.join(lines))


def man(name, fields, act='accept'):
    lines = ['vec %s helper manifest' % name]
    h = enc('Manifest', fields).hex()
    for i in range(0, len(h), 128):
        lines.append('hex %s %s' % (name, h[i:i + 128]))
    if act == 'accept':
        out = []
        dec('Manifest', fields, 'body.', out)
        lines += ['dec %s %s' % (name, o) for o in out]
    lines.append('act %s %s' % (name, act))
    vecs.append('\n'.join(lines))


magic = int(consts['magic'], 16)
H, F = 'helper', 'funeos'
C, D = 'control', 'data'
tok = bytes([1]) + bytes(range(16, 32)) + (40213377).to_bytes(8, 'little') + bytes([1, 0, 1])
play = bytes(range(0x40, 0x50))
vec('hello', H, C, 'HELLO', 4, 1, [('magic', magic), ('major', 1), ('minor', int(consts['minor'])), ('features', 3), ('id', 'svcdemo'), ('version', 20261024)])
vec('hello_stream', H, C, 'HELLO', 4, 76, [('magic', magic), ('major', 1), ('minor', int(consts['minor'])), ('features', 1 << feats['storeClear'] | 1 << feats['heldKeys'] | 1 << feats['loginRedirect'] | 1 << feats['role'] | 1 << feats['marks'] | 1 << feats['favoriteKeys']), ('id', 'tidal'), ('version', 20261029)])
vec('hello_reply', F, C, 'HELLO', 1, 1, [('magic', magic), ('major', 1), ('minor', int(consts['minor'])), ('features', 1 << feats['changed'] | 1 << feats['storeClear'] | 1 << feats['heldKeys'] | 1 << feats['loginRedirect'] | 1 << feats['role'] | 1 << feats['marks'] | 1 << feats['favoriteKeys'] | 1 << feats['updateWait']), ('image', 'v0.3.2-50-g59cfc7c'), ('imageSeq', 3002), ('board', 'v1')] + [('format', f) for f in ['flac', 'mp4', 'wav', 'aiff', 'caf', 'mp3', 'vorbis', 'opus', 'adts']])
vec('ping', F, C, 'PING', 4, 2, [])
vec('ping_reply', H, C, 'PING', 1, 2, [])
vec('ping_helper', H, C, 'PING', 4, 3, [])
vec('quit', F, C, 'QUIT', 0, 3, [('reason', 'idle')])
vec('set_link', F, C, 'SET_LINK', 0, 4, [('up', True), ('generation', 7)])
vec('set_clock', F, C, 'SET_CLOCK', 0, 5, [('unixMs', 1792800000123), ('source', 'anchor'), ('anchorUnixS', 1792799000)])
vec('set_card', F, C, 'SET_CARD', 0, 6, [('key', 0x1122334455667788), ('mounted', True), ('hold', False)])
vec('set_prefs', F, C, 'SET_PREFS', 0, 7, [('pref', [('key', 'quality'), ('value', 'max')])])
vec('set_prefs_debug', F, C, 'SET_PREFS', 0, 75, [('pref', [('key', 'quality'), ('value', 'max')]), ('debug', True)])
vec('set_bulk', F, C, 'SET_BULK', 0, 8, [('paused', True)])
vec('set_secret', F, C, 'SET_SECRET', 4, 9, [('name', 'client_id'), ('value', b'0123456789abcdef')])
vec('set_secret_reply', H, C, 'SET_SECRET', 1, 9, [])
vec('net_hold', H, C, 'NET_HOLD', 0, 10, [('hold', True), ('reason', 'stream')])
vec('login_start', F, C, 'LOGIN_START', 0, 11, [('kind', 'deviceCode')])
vec('login_cancel', F, C, 'LOGIN_CANCEL', 0, 12, [])
vec('logout', F, C, 'LOGOUT', 0, 13, [])
vec('login_state', H, C, 'LOGIN_STATE', 0, 14, [('status', 'pending'), ('kind', 'deviceCode'), ('uri', 'https://link.example.com/ABCDE'), ('userCode', 'ABCDE'), ('expiresS', 300)])
vec('login_state_pkce', H, C, 'LOGIN_STATE', 0, 15, [('status', 'pending'), ('kind', 'pkce'), ('authorizeUrl', 'https://login.example.com/authorize?client_id=x&state=s')])
vec('login_failed', H, C, 'LOGIN_STATE', 0, 16, [('status', 'failed'), ('kind', 'deviceCode'), ('reason', 'expired')])
vec('login_redirect', F, C, 'LOGIN_REDIRECT', 0, 72, [('url', 'https://example.com/auth?code=c0de&state=s')])
vec('page_get', F, C, 'PAGE_GET', 4, 17, [('node', 'home'), ('offset', 0), ('count', 50)])
vec('page', H, C, 'PAGE', 0, 17, [('node', 'home'), ('offset', 0), ('total', 2),
    ('row', [('kind', 'album'), ('key', 101), ('title', 'Album A'), ('subtitle', 'ARTIST'), ('art', 'a101'), ('flags', 0), ('node', 'album:101')]),
    ('row', [('kind', 'track'), ('key', 202), ('title', 'Track \u2160'), ('subtitle', '3:41'), ('flags', 1), ('artistArt', 'a:3f0c9a52-6d1e-4b7a-9c2d-8e5f1a0b7c64'), ('artist', 'Artist'), ('number', 3), ('lengthMs', 221000)])])
vec('search', F, C, 'SEARCH', 4, 18, [('query', 'blue'), ('offset', 0), ('count', 20)])
vec('action', F, C, 'ACTION', 4, 19, [('node', 'album:101'), ('key', 202), ('verb', 'favorite')])
vec('action_reply', H, C, 'ACTION', 1, 19, [])
vec('action_key', F, C, 'ACTION', 4, 81, [('key', 2 << 56 | 101), ('verb', 'unfavorite')])
vec('action_changed', H, C, 'ACTION', 1, 81, [('changed', 'albums')])
vec('action_signed_out', H, C, 'ACTION', 3, 84, ('error', [('code', 13), ('text', 'signed out')]))
vec('favorite_get', F, C, 'FAVORITE_GET', 4, 82, [('key', 202), ('key', 203), ('key', 2 << 56 | 101)])
vec('favorite_get_reply', H, C, 'FAVORITE_GET', 1, 82, [('on', 202), ('on', 2 << 56 | 101), ('off', 203)])
vec('track_info', F, C, 'TRACK_INFO', 4, 20, [('key', 202), ('key', 203)])
vec('tracks', H, C, 'TRACKS', 0, 20, [('track', [('key', 202), ('title', 'Track'), ('artist', 'Artist'), ('album', 'Album A'), ('albumArtist', 'Artist'), ('lengthMs', 221000), ('trackNo', 3), ('discNo', 1), ('art', 'a101'), ('rate', 96000), ('bits', 24), ('format', 'flac'), ('artistArt', 'a:3f0c9a52-6d1e-4b7a-9c2d-8e5f1a0b7c64')])])
vec('tracks_gain', H, C, 'TRACKS', 0, 77, [('track', [('key', 202), ('lengthMs', 221000), ('trackNo', 3), ('trackGain', -650), ('trackPeak', 988000)]), ('track', [('key', 203), ('trackGain', 312), ('trackPeak', 1000000)])])
vec('tracks_favorite_tag', H, C, 'TRACKS', 0, 83, [('track', [('key', 202), (13, b'\x01')])])
vec('page_row_unknown', H, C, 'PAGE', 0, 117, [('node', 'album:101'), ('offset', 0), ('total', 1), ('row', [('kind', 'track'), ('key', 202), ('title', 'Track'), (12, b'\x01')])])
vec('tracks_gain_max', H, C, 'TRACKS', 0, 80, [('track', [('key', 202), ('trackGain', -5101)])], act='fault value')
vec('open', F, D, 'OPEN', 0, 21, [('stream', 1), ('path', 'svcdemo:202'), ('atMs', 0), ('resume', 0)])
vec('open_resume', F, D, 'OPEN', 0, 22, [('stream', 1), ('path', 'svcdemo:202'), ('atMs', 61000), ('resume', 1048576), ('identity', bytes(range(16)))])
vec('open_role', F, D, 'OPEN', 0, 78, [('stream', 3), ('path', 'svcdemo:203'), ('atMs', 0), ('role', 'next')])
vec('open_marks', F, D, 'OPEN', 0, 79, [('stream', 1), ('path', 'svcdemo:202'), ('atMs', 0), ('resume', 1048576), ('identity', bytes(range(16))), ('role', 'heard'), ('resumeSegment', 20), ('resumeSegmentAt', 1040000)])
vec('open_report', F, D, 'OPEN', 0, 85, [('stream', 1), ('path', 'svcdemo:202'), ('atMs', 0), ('resume', 1048576), ('identity', bytes(range(16))), ('report', tok)])
vec('role', F, D, 'ROLE', 0, 0, [('stream', 3), ('role', 'heard')])
vec('opened', H, D, 'OPENED', 0, 21, [('stream', 1), ('gen', 1), ('size', 41234567), ('timed', True), ('lengthSamples', 21216000), ('rate', 96000), ('format', 'flac'), ('identity', bytes(range(16)))])
vec('opened_adts', H, D, 'OPENED', 0, 22, [('stream', 2), ('gen', 1), ('timed', True), ('lengthSamples', 10920612), ('rate', 44100), ('format', 'adts'), ('identity', bytes(range(16))), ('delay', 2048)])
vec('opened_report', H, D, 'OPENED', 0, 86, [('stream', 1), ('gen', 1), ('timed', True), ('lengthSamples', 9746100), ('rate', 44100), ('format', 'flac'), ('identity', bytes(range(16))), ('report', tok)])
vec('data', H, D, 'DATA', 0, 0, [('stream', 1), ('gen', 1), ('offset', 0), ('bytes', b'fLaC\x00\x00\x00\x22')])
vec('data_mark', H, D, 'DATA', 0, 0, [('stream', 1), ('gen', 1), ('offset', 1039990), ('bytes', bytes(range(16))), ('segment', 20), ('segmentAt', 1040000)])
vec('credit', F, D, 'CREDIT', 0, 0, [('stream', 1), ('gen', 1), ('limit', 2621440)])
vec('seek', F, D, 'SEEK', 0, 23, [('stream', 1), ('ms', 120000), ('gen', 2)])
vec('seeked', H, D, 'SEEKED', 0, 23, [('stream', 1), ('gen', 2), ('startSample', 11520000)])
vec('end', H, D, 'END', 0, 24, [('stream', 1), ('gen', 2), ('status', 'ok')])
vec('end_changed', H, D, 'END', 0, 70, [('stream', 1), ('gen', 2), ('status', 'changed')])
vec('end_failed', H, D, 'END', 0, 25, [('stream', 1), ('gen', 2), ('status', 'failed'), ('reason', 'refused')])
vec('close', F, D, 'CLOSE', 0, 26, [('stream', 1)])
vec('lyrics_get', F, C, 'LYRICS_GET', 4, 27, [('key', 202)])
vec('lyrics', H, C, 'LYRICS', 0, 27, [('key', 202), ('text', b'[00:01.00]one\n[00:02.50]two\n')])
vec('lyrics_none', H, C, 'LYRICS', 0, 28, [('key', 203), ('none', True)])
vec('art_get', F, C, 'ART_GET', 4, 29, [('art', 'a101'), ('px', 320), ('offset', 0), ('gen', 1)])
vec('art_data', H, D, 'ART_DATA', 0, 29, [('art', 'a101'), ('total', 6), ('offset', 0), ('data', b'\xff\xd8\xff\xe0\x00\x10'), ('last', True), ('gen', 1)])
vec('play_event', F, C, 'PLAY_EVENT', 0, 30, [('key', 202), ('startUnixMs', 1792800000123), ('startMs', 0), ('endUnixMs', 1792800230456), ('endMs', 221000), ('action', [('unixMs', 1792800061200), ('ms', 61000), ('kind', 'stop')]), ('action', [('unixMs', 1792800070300), ('ms', 61000), ('kind', 'start')]), ('context', 'album:101'), ('report', tok), ('play', play)])
vec('event_ack', H, C, 'EVENT_ACK', 0, 31, [('answer', [('play', play), ('result', 'kept')]), ('answer', [('play', bytes(range(0x50, 0x60))), ('result', 'refused')]), ('retryMs', 60000)])
vec('file_open', H, C, 'FILE_OPEN', 4, 32, [('path', 'dl/202.part'), ('mode', 'create'), ('reserve', 41234567)])
vec('file_open_reply', F, C, 'FILE_OPEN', 1, 32, [('size', 0)])
vec('file_open_error', F, C, 'FILE_OPEN', 3, 33, ('error', [('code', 9), ('text', 'no card')]))
vec('file_rename', H, C, 'FILE_RENAME', 4, 34, [('from', 'dl/202.part'), ('to', 'dl/202.fdt')])
vec('file_unlink', H, C, 'FILE_UNLINK', 4, 35, [('path', 'dl/201.fdt')])
vec('file_mkdir', H, C, 'FILE_MKDIR', 4, 36, [('path', 'dl')])
vec('file_sync', H, C, 'FILE_SYNC', 4, 37, [('path', 'dl')])
vec('file_list', H, C, 'FILE_LIST', 4, 38, [('path', 'dl'), ('offset', 0)])
vec('file_list_reply', F, C, 'FILE_LIST', 1, 38, [('entry', [('name', '202.fdt'), ('size', 41234567), ('dir', False)]), ('entry', [('name', 'art'), ('size', 0), ('dir', True)]), ('more', False)])
vec('file_stat', H, C, 'FILE_STAT', 4, 39, [('path', 'dl/202.fdt')])
vec('file_stat_reply', F, C, 'FILE_STAT', 1, 39, [('size', 41234567), ('dir', False), ('mtimeS', 1792800000)])
vec('store_put', H, C, 'STORE_PUT', 4, 40, [('name', 'session.bin'), ('offset', 0), ('data', b'\x01\x02\x03\x04'), ('last', True)])
vec('store_put_reply', F, C, 'STORE_PUT', 1, 40, [])
vec('store_get', H, C, 'STORE_GET', 4, 41, [('name', 'session.bin'), ('offset', 0)])
vec('store_get_reply', F, C, 'STORE_GET', 1, 41, [('data', b'\x01\x02\x03\x04'), ('total', 4), ('last', True)])
vec('store_del', H, C, 'STORE_DEL', 4, 42, [('name', 'offline.bin')])
vec('store_clear', H, C, 'STORE_CLEAR', 4, 74, [])
vec('store_clear_reply', F, C, 'STORE_CLEAR', 1, 74, [])
vec('notice', H, C, 'NOTICE', 0, 43, [('title', 'svcdemo'), ('text', 'keys saved')])
vec('status', H, C, 'STATUS', 0, 44, [('signedIn', True), ('account', 'demo'), ('locked', False), ('downloads', 12), ('queued', 3)])
vec('status_secrets', H, C, 'STATUS', 0, 73, [('signedIn', False), ('secret', 'client_id'), ('secret', 'client_secret')])
vec('unknown_tag', H, C, 'NOTICE', 0, 45, [('title', 'svcdemo'), (9, b'\x01\x02')])
vec('unknown_type', H, C, 0x7f, 0, 46, [], act='skip', raw=struct.pack('<HBBH', 3, 0x7f, 0, 46) + b'\x01\x00\x00')
vec('hello_magic', H, C, 'HELLO', 4, 1, [('magic', 0x50434446), ('major', 1), ('minor', 0), ('id', 'svcdemo'), ('version', 1)], act='fault magic')
vec('quit_from_helper', H, C, 'QUIT', 0, 47, [('reason', 'idle')], act='fault direction')
vec('hello_reply_from_helper', H, C, 'HELLO', 1, 1, [('magic', magic), ('major', 1)], act='fault direction')
vec('data_on_control', H, C, 'DATA', 0, 0, [('stream', 1), ('gen', 1), ('offset', 0), ('bytes', b'x')], act='fault socket')
vec('notice_on_data', H, D, 'NOTICE', 0, 48, [('title', 'x')], act='fault socket')
vec('role_on_control', F, C, 'ROLE', 0, 0, [('stream', 3), ('role', 'heard')], act='fault socket')
vec('role_from_helper', H, D, 'ROLE', 0, 0, [('stream', 3), ('role', 'heard')], act='fault direction')
vec('notice_cap', H, C, 'NOTICE', 0, 49, [('title', 'x' * 33)], act='fault cap')
vec('notice_text', H, C, 'NOTICE', 0, 50, [('title', 'a\x1bb')], act='fault text')
vec('unknown_empty', H, C, 'NOTICE', 0, 51, [(5, b'')], act='accept')
vec('page_rows', H, C, 'PAGE', 0, 52, [('total', 201)] + [('row', [('kind', 'track'), ('key', i)]) for i in range(201)], act='fault cap')
vec('page_get_count', F, C, 'PAGE_GET', 4, 53, [('node', 'home'), ('count', 201)], act='fault cap')
vec('opened_rate', H, D, 'OPENED', 0, 54, [('stream', 1), ('gen', 1), ('rate', 12345)], act='fault value')
vec('opened_samples', H, D, 'OPENED', 0, 55, [('stream', 1), ('gen', 1), ('rate', 44100), ('lengthSamples', 44100 * 86400 + 1)], act='fault value')
vec('opened_delay_flac', H, D, 'OPENED', 0, 67, [('stream', 1), ('gen', 1), ('rate', 44100), ('lengthSamples', 441000), ('format', 'flac'), ('delay', 1024)], act='fault value')
vec('opened_delay_cap', H, D, 'OPENED', 0, 68, [('stream', 1), ('gen', 1), ('rate', 44100), ('lengthSamples', 4410000), ('format', 'adts'), ('delay', 441001)], act='fault value')
vec('opened_delay_length', H, D, 'OPENED', 0, 69, [('stream', 1), ('gen', 1), ('rate', 44100), ('lengthSamples', 2048), ('format', 'adts'), ('delay', 2048)], act='fault value')
vec('art_data_past', H, D, 'ART_DATA', 0, 56, [('art', 'a1'), ('total', 4), ('offset', 2), ('data', b'abc')], act='fault value')
vec('length', H, C, 'NOTICE', 0, 57, [], act='fault length', raw=struct.pack('<HBBH', 5, msgs['NOTICE'], 0, 57) + b'\x01\x01\x00')
vec('reserved_flags', H, C, 'NOTICE', 0x08, 58, [], act='fault reservedFlags', raw=struct.pack('<HBBH', 0, msgs['NOTICE'], 0x08, 58))
vec('short', H, C, 'NOTICE', 0, 0, [], act='fault short', raw=b'\x00\x00\x68')
vec('overrun', H, C, 'NOTICE', 0, 59, [], act='fault codec', raw=struct.pack('<HBBH', 3, msgs['NOTICE'], 0, 59) + b'\x01\x05\x00')
vec('bool_value', H, C, 'STATUS', 0, 60, [], act='fault codec', raw=struct.pack('<HBBH', 4, msgs['STATUS'], 0, 60) + b'\x01\x01\x00\x02')
vec('file_open_mode', H, C, 'FILE_OPEN', 4, 61, [('path', 'dl/a'), ('mode', 9)], act='fault value')
vec('page_row_kind', H, C, 'PAGE', 0, 62, [('row', [('kind', 40), ('key', 1)])], act='fault value')
vec('duplicate', H, C, 'NOTICE', 0, 63, [('title', 'a'), ('title', 'b')], act='fault codec')
vec('width', H, C, 'STATUS', 0, 64, [], act='fault codec', raw=struct.pack('<HBBH', 5, msgs['STATUS'], 0, 64) + b'\x01\x02\x00\x01\x00')
vec('error_without_reply', F, C, 'FILE_OPEN', 2, 65, [], act='fault codec', raw=struct.pack('<HBBH', 4, msgs['FILE_OPEN'], 2, 65) + b'\x01\x01\x00\x09')
vec('art_get_error', H, C, 'ART_GET', 3, 66, ('error', [('code', 6), ('text', 'not found')]))
vec('page_flags', H, C, 'PAGE', 0, 87, [('node', 'downloads'), ('offset', 0), ('total', 3),
    ('row', [('kind', 'album'), ('key', 2 << 56 | 101), ('title', 'Album A'), ('node', 'dl:album:6c1e0f2a9b3d4e57'), ('flags', int(consts['rowLocal'], 16) | int(consts['rowDownloaded'], 16))]),
    ('row', [('kind', 'track'), ('key', 202), ('title', 'Track'), ('flags', int(consts['rowDownloading'], 16) | int(consts['rowDownloadFailed'], 16))]),
    ('row', [('kind', 'node'), ('title', 'old downloads'), ('subtitle', '12 MB'), ('node', 'old'), ('flags', int(consts['rowDownloaded'], 16) | int(consts['rowDownloadBelow'], 16))])])
vec('refresh', H, C, 'REFRESH', 0, 88, [('node', 'downloads'), ('node', 'dl:album:6c1e0f2a9b3d4e57')])
vec('tracks_album_gain', H, C, 'TRACKS', 0, 89, [('track', [('key', 202), ('trackGain', -650), ('trackPeak', 988000), ('albumGain', -720), ('albumPeak', 999000)])])
vec('tracks_album_gain_max', H, C, 'TRACKS', 0, 90, [('track', [('key', 202), ('albumGain', 5101)])], act='fault value')
vec('status_download', H, C, 'STATUS', 0, 91, [('signedIn', True), ('downloads', 12), ('queued', 3), ('dlKey', bytes.fromhex('5d10a73c0042e918')), ('removing', True)])
vec('hello_reply_fault', F, C, 'HELLO', 1, 92, [('magic', magic), ('major', 1), ('minor', int(consts['minor'])), ('features', 0), ('board', 'v1'), ('lastFault', True)])
vec('file_unlink_tree', H, C, 'FILE_UNLINK', 4, 93, [('path', 'k/5d10a73c0042e918'), ('tree', True)])
vec('file_unlink_more', F, C, 'FILE_UNLINK', 1, 93, [('more', True)])
vec('action_download', F, C, 'ACTION', 4, 94, [('node', 'album:101'), ('key', 2 << 56 | 101), ('verb', 'download')])
vec('action_full', H, C, 'ACTION', 3, 94, ('error', [('code', 14), ('text', 'downloads full')]))
vec('set_update', F, C, 'SET_UPDATE', 0, 95, [('due', True)])
vec('status_job', H, C, 'STATUS', 0, 96, [('signedIn', True), ('downloads', 12), ('queued', 3), ('job', True)])
vec('quit_low_memory', F, C, 'QUIT', 0, 97, [('reason', 'lowMemory')])
vec('hello_update_wait', H, C, 'HELLO', 4, 98, [('magic', magic), ('major', 1), ('minor', int(consts['minor'])), ('features', 1 << feats['updateWait']), ('id', 'paddle'), ('version', 1)])
vec('buffer', F, C, 'BUFFER', 0, 99, [('index', 0), ('width', 240), ('height', 320), ('stride', 480), ('format', 'rgb565')])
vec('buffer_a105', F, C, 'BUFFER', 0, 100, [('index', 1), ('width', 720), ('height', 1280), ('stride', 2880), ('format', 'xrgb8888')])
vec('frame', H, C, 'FRAME', 0, 101, [('index', 0), ('x0', 0), ('y0', 0), ('x1', 240), ('y1', 320)])
vec('frame_rect', H, C, 'FRAME', 0, 102, [('index', 1), ('x0', 96), ('y0', 140), ('x1', 112), ('y1', 156)])
vec('done', F, C, 'DONE', 0, 103, [('index', 1)])
vec('input_down', F, C, 'INPUT', 0, 104, [('kind', 'down'), ('x', 120), ('y', 200), ('pointer', 0), ('ms', 1500)])
vec('input_move', F, C, 'INPUT', 0, 105, [('kind', 'move'), ('x', 124), ('y', 210), ('pointer', 0), ('ms', 1516)])
vec('input_up', F, C, 'INPUT', 0, 106, [('kind', 'up'), ('x', 124), ('y', 212), ('pointer', 0), ('ms', 1532)])
vec('input_key', F, C, 'INPUT', 0, 107, [('kind', 'keyDown'), ('key', 'knobSelect'), ('ms', 1600)])
vec('input_key_up', F, C, 'INPUT', 0, 108, [('kind', 'keyUp'), ('key', 'knobSelect'), ('ms', 1700)])
vec('input_turn', F, C, 'INPUT', 0, 109, [('kind', 'turn'), ('key', 'knobTurn'), ('steps', -2), ('ms', 1800)])
vec('cancel', F, C, 'CANCEL', 0, 110, [])
vec('pause', F, C, 'PAUSE', 0, 111, [])
vec('resume', F, C, 'RESUME', 0, 112, [])
vec('frame_index', H, C, 'FRAME', 0, 113, [('index', 2), ('x0', 0), ('y0', 0), ('x1', 8), ('y1', 8)], act='fault cap')
vec('frame_from_funeos', F, C, 'FRAME', 0, 114, [('index', 0), ('x0', 0), ('y0', 0), ('x1', 8), ('y1', 8)], act='fault direction')
vec('buffer_from_helper', H, C, 'BUFFER', 0, 115, [('index', 0), ('width', 240), ('height', 320), ('stride', 480), ('format', 'rgb565')], act='fault direction')
vec('frame_on_data', H, D, 'FRAME', 0, 116, [('index', 0), ('x0', 0), ('y0', 0), ('x1', 8), ('y1', 8)], act='fault socket')
mhead = [('id', 'paddle'), ('name', 'PADDLE'), ('version', 1), ('major', 1), ('minor', int(consts['minor']))]
msize = [('memKb', 4096), ('storeKb', 64), ('maxFileMb', 1)]
canvas = [('caps', 1 << enums['CAP']['canvas'])] + msize + [('kind', 'canvas')]


def icon(b, px, sha):
    return ('icon', [('board', b), ('px', px), ('bytes', 4096), ('sha', sha)])


man('manifest_canvas', mhead + [('board', 'v1'), ('board', 'r1'), ('board', 'a105')] + canvas +
    [icon('v1', 116, bytes(range(32))), icon('r1', 232, bytes(range(32, 64))), icon('a105', 348, bytes(range(64, 96))),
     ('api', 1), ('key', 'knobSelect'), ('screenHold', True)])
man('manifest_pages_home', mhead + [('board', 'v1')] + msize + [('kind', 'pages'), icon('v1', 116, bytes(range(32))), ('home', True)])
man('manifest_icon_board', mhead + [('board', 'v1')] + canvas + [icon('a105', 348, bytes(range(32))), ('api', 1)], act='refuse icon')
man('manifest_icon_twice', mhead + [('board', 'v1')] + canvas + [icon('v1', 116, bytes(range(32))), icon('v1', 58, bytes(range(32))), ('api', 1)], act='refuse icon')
man('manifest_icon_sha', mhead + [('board', 'v1')] + canvas + [icon('v1', 116, bytes(range(31))), ('api', 1)], act='refuse icon')
man('manifest_icon_px', mhead + [('board', 'v1')] + canvas + [icon('v1', 513, bytes(range(32))), ('api', 1)], act='refuse caps')
man('manifest_pages_api', mhead + [('board', 'v1')] + msize + [('kind', 'pages'), ('api', 1)], act='refuse kind')
man('manifest_api_no_kind', mhead + [('board', 'v1')] + msize + [('api', 1)], act='refuse kind')
man('manifest_kind_unknown', mhead + [('board', 'v1')] + msize + [('kind', 2)], act='refuse kind')
man('manifest_key_twice', mhead + [('board', 'v1')] + canvas + [('api', 1), ('key', 'knobSelect'), ('key', 'knobSelect')], act='refuse key')
print('\n'.join(vecs))
