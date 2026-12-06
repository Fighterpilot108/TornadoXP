"""TornadoXP weather radio - turn a warning product's text into a spoken script, weather-radio style.

    python nwr_script.py <product.txt>      prints the script

Drops the coded parts (WMO header, UGC and VTEC lines, LAT...LON, TIME...MOT...LOC, tag block, $$), keeps the
readable body, and spells out what a voice would trip on: times with time zones, state abbreviations, mph,
"...HEADLINE..." blocks, ALL CAPS words (read as words, not letters). Standard library only.
"""
import re
import sys

ZONES = {'CDT': 'Central Daylight Time', 'CST': 'Central Standard Time', 'EDT': 'Eastern Daylight Time',
         'EST': 'Eastern Standard Time', 'MDT': 'Mountain Daylight Time', 'MST': 'Mountain Standard Time',
         'PDT': 'Pacific Daylight Time', 'PST': 'Pacific Standard Time'}
STATES = {'AL': 'Alabama', 'AR': 'Arkansas', 'IA': 'Iowa', 'IL': 'Illinois', 'IN': 'Indiana', 'KS': 'Kansas',
          'KY': 'Kentucky', 'LA': 'Louisiana', 'MI': 'Michigan', 'MN': 'Minnesota', 'MO': 'Missouri',
          'MS': 'Mississippi', 'NE': 'Nebraska', 'ND': 'North Dakota', 'OK': 'Oklahoma', 'SD': 'South Dakota',
          'TN': 'Tennessee', 'TX': 'Texas', 'WI': 'Wisconsin', 'GA': 'Georgia', 'OH': 'Ohio', 'CO': 'Colorado'}
KEEP_CAPS = {'NOAA', 'US', 'I'}
# short ALL CAPS words that are words, not codes to spell out
SHORT_WORDS = {'NOW', 'THE', 'AND', 'FOR', 'ARE', 'YOU', 'NOT', 'ALL', 'OUT', 'OFF', 'GET', 'MAY', 'CAN', 'HAS',
               'WAS', 'ITS', 'IN', 'ON', 'AT', 'TO', 'OF', 'OR', 'BE', 'IS', 'IT', 'AN', 'AS', 'BY', 'IF', 'NO',
               'DO', 'GO', 'UP', 'SO', 'WE', 'MPH', 'BIG', 'TOP', 'WAY', 'NEW', 'ONE', 'TWO', 'SIX', 'TEN'}


def say_time(m):
    hhmm, ampm, zone = m.group(1), m.group(2), m.group(3)
    h, mi = (int(hhmm[:-2]), int(hhmm[-2:])) if len(hhmm) > 2 else (int(hhmm), 0)
    t = str(h) if mi == 0 else '%d %s' % (h, ('oh %d' % mi) if mi < 10 else str(mi))
    return '%s %s M, %s' % (t, ampm, ZONES.get(zone, zone))


def soften_caps(text):
    # ALL CAPS words are read as words; short state codes after a place name become state names
    def word(m):
        w = m.group(0)
        if w in KEEP_CAPS:
            return w
        if len(w) <= 3 and w not in SHORT_WORDS:  # airport and agency codes: "RDU" -> "R D U"
            return ' '.join(w)
        return w.capitalize() if len(w) > 1 else w
    return re.sub(r'\b[A-Z][A-Z]+\b', word, text)


def script(text):
    text = text.replace('\r', '')
    lines = text.split('\n')
    office = None
    for ln in lines:
        m = re.match(r'National Weather Service (.+?)( [A-Z]{2})?$', ln.strip())
        if m:
            office = m.group(1)
            break
    # body: from the first "..." headline or the first "The National Weather Service" sentence, to the tags
    body = '\n'.join(lines)
    body = re.sub(r'\b(\d{3,4}) (A|P)M (CDT|CST|EDT|EST|MDT|MST|PDT|PST)\b', say_time, body)
    start = min([i for i in (body.find('\n...'), body.find('The National Weather Service')) if i >= 0] or [0])
    body = body[start:]
    for stop in ('\n&&', '\nLAT...LON', '\n$$'):
        if stop in body:
            body = body[:body.index(stop)]

    # "...A TORNADO WARNING REMAINS IN EFFECT UNTIL 345 PM CDT FOR CENTRAL\nWINONA...EASTERN BUFFALO..." blocks
    def headline(m):
        h = re.sub(r'\s+', ' ', m.group(1)).replace('...', ', ').strip()
        return '\n' + h.lower().capitalize() + '.\n\n'
    body = re.sub(r'\n\.\.\.(.*?)\.\.\.\n\n', headline, '\n' + body, flags=re.S)
    body = body.replace('PRECAUTIONARY/PREPAREDNESS ACTIONS...', '')
    # "..." at a line end: after a lead-in word it runs on ("will be near...\n Winona"), at the end of a
    # paragraph it ends the sentence ("...North Carolina...\n\n* Until"), inside a list it is a pause
    body = re.sub(r'\b(for|near|include|includes)\.\.\.[ \t]*\n', r'\1 ', body, flags=re.I)
    body = re.sub(r'\.\.\.[ \t]*\n[ \t]*\n\* Until', ',\nuntil', body)  # "...counties...\n\n* Until 100 PM"
    body = re.sub(r'\.\.\.[ \t]*\n[ \t]*\n', '.\n\n', body)
    body = re.sub(r'\.\.\.[ \t]*\n', ',\n', body)
    body = re.sub(r'\n\* ', '\n', body)                         # warning bullets
    body = re.sub(r'(HAZARD|SOURCE|IMPACT)\.\.\.', lambda m: m.group(1).capitalize() + ': ', body)
    body = re.sub(r'\s+', ' ', body)                             # unwrap
    body = body.replace('...', ', ')
    body = re.sub(r'\bmph\b', 'miles per hour', body)
    body = re.sub(r'\b([A-Z][a-z]+(?: [A-Z][a-z]+)*) (%s)\b' % '|'.join(STATES), lambda m: m.group(1) + ', ' + STATES[m.group(2)], body)
    body = soften_caps(body)
    body = re.sub(r'\s+([,.])', r'\1', body)
    body = re.sub(r'\s+', ' ', body).strip()
    if body.startswith('The National Weather Service'):  # the product already says who issued it
        return body
    intro = 'Here is a statement from the National Weather Service%s.' % (' in ' + office if office else '')
    return intro + ' ' + body


if __name__ == '__main__':
    print(script(open(sys.argv[1], encoding='utf-8', errors='replace').read()))
