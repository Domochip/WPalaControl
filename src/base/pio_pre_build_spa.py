import os
import re
import hashlib
from html import escape

# Pages of the web UI: template id -> fragment files, one "part" per file.
# Files ending with a number get that number as part id ('0', '1', '2'), used in API endpoints;
# other files get an empty part id.
PAGES = {
    'tpl-status': ['src/base/data/status0.html', 'src/base/data/status1.html', 'src/data/status2.html'],
    'tpl-config': ['src/base/data/config1.html', 'src/base/data/config0.html', 'src/data/config2.html', 'src/base/data/maintenance.html'],
    'tpl-fw':     ['src/base/data/fw.html'],
}

# Application tabs: any src/data/*.html file starting with <!-- tab: Title --> is a page of its own,
# with a tab placed after Overview. The tab icon is the file's <svg data-tab-icon> element (removed from the page).
# Like other parts, a filename ending with a number gives the part id ('chrono2.html' -> '2').
APP_TABS_FOLDER = 'src/data'
TAB_COMMENT = re.compile(r'^\s*<!--\s*tab:\s*(.+?)\s*-->\s*', flags=re.DOTALL)
TAB_ICON = re.compile(r'<svg\b[^>]*\bdata-tab-icon\b[^>]*>.*?</svg>\s*', flags=re.DOTALL)

# Returns the application tabs as a list of (title, slug, source file), sorted by filename
def find_app_tabs(folder):
    tabs = []
    if not os.path.isdir(folder):
        return tabs
    for name in sorted(os.listdir(folder)):
        if not name.endswith('.html'):
            continue
        source = f'{folder}/{name}'
        with open(source, 'r', encoding='utf-8') as f:
            match = TAB_COMMENT.match(f.read())
        if match:
            tabs.append((match.group(1), re.sub(r'[^A-Za-z0-9]', '', match.group(1)), source))
    return tabs

# Returns the value of a #define macro from a C/C++ header (quotes removed)
def extract_macro_value(file_path, macro_name):
    with open(file_path, 'r') as file:
        content = file.read()
        pattern = rf'#define\s+{macro_name}\s+"?([^"\s]+)"?'
        match = re.search(pattern, content)
        if match:
            return match.group(1)
        else:
            raise ValueError(f"{macro_name} not found in {file_path}")

# Returns a short hash of a file content, used to version a resource URL (cache busting)
def file_hash(file_path):
    with open(file_path, 'rb') as f:
        return hashlib.sha1(f.read()).hexdigest()[:8]

# Reads a fragment file and returns (part_id, markup, script):
#   - part_id : number at the end of the filename ('status1.html' -> '1'), '' if none
#   - markup  : the HTML without its <script> blocks (nor the tab comment and icon of an application tab)
#   - script  : the content of its <script> blocks
def read_part(source):
    match = re.search(r'(\d+)\.html$', os.path.basename(source))
    part_id = match.group(1) if match else ''
    with open(source, 'r', encoding='utf-8') as f:
        html = f.read()
    html = TAB_ICON.sub('', TAB_COMMENT.sub('', html, count=1), count=1)
    script = '\n'.join(re.findall(r'<script>(.*?)</script>', html, flags=re.DOTALL))
    markup = re.sub(r'<script>.*?</script>', '', html, flags=re.DOTALL).strip()
    return part_id, markup, script

# Returns the tab icon (<svg data-tab-icon>) of an application tab file, without its data-tab-icon attribute
def read_tab_icon(source):
    with open(source, 'r', encoding='utf-8') as f:
        match = TAB_ICON.search(f.read())
    # decorative: the tab is named by its text
    return re.sub(r'\s+data-tab-icon\b', ' aria-hidden="true"', match.group(0).strip(), count=1) if match else ''

# Builds one page as HTML: a <template> holding each part's markup in <div data-part="ID">,
# followed by a <script> registering each part's script as an init function:
#   registerPart('<templateId>', 'ID', function (root, id) { ...script... });
def build_page(template_id, sources):
    print(f'Building {template_id} from {", ".join(os.path.basename(s) for s in sources)}')
    parts = [read_part(source) for source in sources]
    template = ''.join(f'<div data-part="{part_id}">\n{markup}\n</div>\n' for part_id, markup, _ in parts)
    script = ''.join(f"registerPart('{template_id}', '{part_id}', function (root, id) {{\n{js}\n}});\n"
                     for part_id, _, js in parts if js.strip())
    return f'<template id="{template_id}">\n{template}</template>\n<script>\n{script}</script>\n'

# Reads the template file, replaces {{KEY}} placeholders, <!-- APP_TABS --> with the application tab buttons
# and <!-- PAGES --> with all pages (application tab pages included, each declared with appTab()),
# producing a single self-contained index.html
def build_spa(template_file, pages, output_file, placeholders=None, app_tabs=()):
    print(f'Building SPA -> {os.path.basename(output_file)}')
    if placeholders is None:
        placeholders = {}

    with open(template_file, 'r', encoding='utf-8') as f:
        html = f.read()

    for key, value in placeholders.items():
        html = html.replace(f'{{{{{key}}}}}', value)

    buttons = ''.join(f'<button type="button" class="tab" id="menu{slug}">{read_tab_icon(source)}{escape(title)}</button>\n'
                      for title, slug, source in app_tabs)
    html = html.replace('<!-- APP_TABS -->', buttons)

    pages_html = '\n'.join(build_page(template_id, sources) for template_id, sources in pages.items())
    for title, slug, source in app_tabs:
        pages_html += '\n' + build_page(f'tpl-{slug.lower()}', [source])
        pages_html += f"<script>appTab('#menu{slug}', 'tpl-{slug.lower()}');</script>\n"
    html = html.replace('<!-- PAGES -->', pages_html)

    with open(output_file, 'w', encoding='utf-8') as f:
        f.write(html)

print('--- pio_pre_build_spa.py start ---')

build_spa(
    'src/base/data/index_template.html',
    PAGES,
    'src/base/data/index.html',
    placeholders={
        'APP_MODEL': extract_macro_value('./src/Main.h', 'CUSTOM_APP_MODEL'),
        'CSS_HASH': file_hash('src/base/data/base.css'),
    },
    app_tabs=find_app_tabs(APP_TABS_FOLDER),
)

print('--- pio_pre_build_spa.py end ---')
print()
