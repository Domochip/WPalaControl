import os
import re
import glob
import gzip

Import('env')

# Web files are minified before being gzipped into the headers: only the copy that goes into flash, the files in data/ stay readable.
# To flash the readable pages (debugging in the browser), add to the env section of platformio.ini:
#   custom_web_minify = no
MINIFY = env.GetProjectOption('custom_web_minify', 'yes').strip().lower() not in ('no', 'false', '0', 'off')

# ---------- Minifier ----------
# Conservative: removes comments, indentation, blank lines and useless spaces.
# Line breaks are kept (no automatic semicolon insertion issue). Strings and regex literals are left as they are,
# template literals too except their indentation (HTML markup, where white space collapses anyway).

JS_SPACE_DROP = set('{}()[];,:=?&|*%^~>')  # a space next to one of these is useless ('<' kept apart: "a < !--b" would become a comment)
JS_REGEX_AFTER_WORDS = {'return', 'typeof', 'instanceof', 'in', 'of', 'new', 'delete', 'void', 'throw', 'case', 'do', 'else', 'yield', 'await'}


class JsMinifier:
    def __init__(self, src):
        self.s = src
        self.out = []
        self.pending_space = False
        self.last = None  # last significant token: ('w', word) / ('p', punctuator) / ('v', literal value)

    def last_char(self):
        return self.out[-1][-1] if self.out else '\n'

    # Appends text, preceded by the pending space when it is needed
    def emit(self, text):
        if self.pending_space:
            self.pending_space = False
            prev = self.last_char()
            if prev not in ' \n' and prev not in JS_SPACE_DROP and text[0] not in JS_SPACE_DROP:
                self.out.append(' ')
        self.out.append(text)

    def newline(self):
        self.pending_space = False
        if self.out and self.last_char() != '\n':
            self.out.append('\n')

    def regex_allowed(self):
        if self.last is None:
            return True
        kind, value = self.last
        if kind == 'w':
            return value in JS_REGEX_AFTER_WORDS
        if kind == 'p':
            return value not in ')]}'
        return False

    # Copies a quoted string starting at i, returns the index after it
    def string(self, i):
        s, q, j = self.s, self.s[i], i + 1
        while s[j] != q:
            j += 2 if s[j] == '\\' else 1
        self.emit(s[i:j + 1])
        self.last = ('v', '')
        return j + 1

    # Copies a template literal starting at i (minifying its ${...} expressions), returns the index after it
    def template(self, i):
        s, j = self.s, i + 1
        self.emit('`')
        text = []
        while s[j] != '`':
            if s[j] == '\\':
                text.append(s[j:j + 2])
                j += 2
            elif s.startswith('${', j):
                self.out.append(''.join(text) + '${')
                text = []
                self.last = ('p', '{')
                j = self.code(j + 2, in_expr=True)
                self.emit('}')
            elif s[j] == '\n':
                text.append('\n')
                j += 1
                while s[j] in ' \t':  # indentation of the markup
                    j += 1
            else:
                text.append(s[j])
                j += 1
        self.out.append(''.join(text) + '`')
        self.last = ('v', '')
        return j + 1

    # Copies a regex literal starting at i, returns the index after it, or None if it isn't one (division)
    def regex(self, i):
        s, j, in_class = self.s, i + 1, False
        while True:
            c = s[j]
            if c == '\n':
                return None
            if c == '\\':
                j += 2
                continue
            if c == '[':
                in_class = True
            elif c == ']':
                in_class = False
            elif c == '/' and not in_class:
                break
            j += 1
        j += 1
        while j < len(s) and (s[j].isalnum() or s[j] in '_$'):  # flags
            j += 1
        self.emit(s[i:j])
        self.last = ('v', '')
        return j

    # Minifies code from i to the end (or to the '}' closing a template literal expression), returns the index after it
    def code(self, i, in_expr=False):
        s, n, depth = self.s, len(self.s), 0
        while i < n:
            c = s[i]
            if c in ' \t\r':
                self.pending_space = True
                i += 1
            elif c == '\n':
                self.newline()
                i += 1
            elif s.startswith('//', i):
                i = s.find('\n', i)
                if i < 0:
                    i = n
            elif s.startswith('/*', i):
                j = s.index('*/', i + 2)
                if '\n' in s[i:j]:
                    self.newline()
                else:
                    self.pending_space = True
                i = j + 2
            elif c in '\'"':
                i = self.string(i)
            elif c == '`':
                i = self.template(i)
            elif c == '/' and self.regex_allowed() and (r := self.regex(i)) is not None:
                i = r
            elif c.isalnum() or c in '_$':
                j = i
                while j < n and (s[j].isalnum() or s[j] in '_$'):
                    j += 1
                word = s[i:j]
                self.emit(word)
                self.last = ('v', '') if word[0].isdigit() else ('w', word)
                i = j
            else:
                if in_expr:
                    if c == '{':
                        depth += 1
                    elif c == '}':
                        if depth == 0:
                            self.pending_space = False
                            return i + 1
                        depth -= 1
                self.emit(c)
                self.last = ('p', c)
                i += 1
        return i


def minify_js(src):
    m = JsMinifier(src)
    m.code(0)
    return ''.join(m.out).strip('\n')


# CSS: comments, indentation, blank lines and spaces around { } ; , > and after : removed (strings kept, calc() spaces too)
def minify_css(src):
    parts = re.split(r'("(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'|/\*.*?\*/)', src, flags=re.S)
    out = []
    for k, part in enumerate(parts):
        if k % 2:  # string or comment
            if not part.startswith('/*'):
                out.append(part)
            continue
        part = re.sub(r'[ \t\r]*\n\s*', '\n', part)  # indentation and blank lines
        part = re.sub(r'[ \t]+', ' ', part)
        part = re.sub(r'\s*([{};,>])\s*', r'\1', part)
        part = re.sub(r':\s+', ':', part)  # "color: red" (a space before ':' is kept: "a :hover" differs from "a:hover")
        out.append(part)
    return ''.join(out).strip()


# HTML: comments, indentation and blank lines removed; <script> and <style> contents minified
def minify_html(src):
    out = []
    pos = 0
    for m in re.finditer(r'(<script\b[^>]*>)(.*?)(</script>)|(<style\b[^>]*>)(.*?)(</style>)', src, flags=re.S | re.I):
        out.append(minify_markup(src[pos:m.start()]))
        if m.group(1):
            out.append(m.group(1) + minify_js(m.group(2)) + m.group(3))
        else:
            out.append(m.group(4) + minify_css(m.group(5)) + m.group(6))
        pos = m.end()
    out.append(minify_markup(src[pos:]))
    return ''.join(out).strip()


def minify_markup(src):
    src = re.sub(r'<!--.*?-->', '', src, flags=re.S)
    return re.sub(r'[ \t\r]*\n\s*', '\n', src)


# Content that goes into the header: the web file, minified unless custom_web_minify = no
def web_content(filename):
    with open(filename, 'rb') as webfile:
        content = webfile.read()
    if not MINIFY:
        return content
    text = content.decode('utf-8')
    if filename.endswith('.js'):
        text = minify_js(text)
    elif filename.endswith('.css'):
        text = minify_css(text)
    elif filename.endswith('.html'):
        text = minify_html(text)
    return text.encode('utf-8')


# ---------- Headers ----------

# Gzips the content in memory then writes it as a C++ PROGMEM byte array header: const PROGMEM char <name>gz[] = {...};
def convert_file_to_cppheader(filename, content):
    gz_bytes = gzip.compress(content, compresslevel=9)
    varname = os.path.basename(filename).replace(' ', '').replace('.', '').replace('-', '')
    with open(filename + '.gz.h', 'w') as hfile:
        hfile.write('const PROGMEM char ' + varname + 'gz[] = {')
        hfile.write(','.join(hex(b) for b in gz_bytes))
        hfile.write('};')

# Returns True if the .gz.h header is missing or its decompressed content differs from the expected content
# (web file changed, or minify turned on/off). The header is decoded from hex back to bytes and decompressed in memory
def is_convert_needed(filename, content):
    hfilename = filename + '.gz.h'
    if not os.path.exists(hfilename):
        return True
    with open(hfilename) as hfile:
        # one line header: keep content between '{' and '}' and split hex values by ','
        line = hfile.readline()
        hexvalues = line[line.find('{') + 1:line.find('}')].split(',')
    return gzip.decompress(bytes(int(h, 16) for h in hexvalues)) != content

# Convert all Web Files in a folder
def convert_webfiles(pattern):
    for file in glob.glob(pattern):
        content = web_content(file)
        if is_convert_needed(file, content):
            print('Converting %s to header%s' % (file, ' (minified)' if MINIFY else ''))
            convert_file_to_cppheader(file, content)

print('--- pio_pre_webfiles_to_headers.py start ---')

convert_webfiles('./src/base/data/*.js')
convert_webfiles('./src/base/data/*.css')
convert_webfiles('./src/base/data/index.html')

print('--- pio_pre_webfiles_to_headers.py end ---')
print()
