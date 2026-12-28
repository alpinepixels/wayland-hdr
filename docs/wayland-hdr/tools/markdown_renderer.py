"""Deterministic offline Mermaid-subset to inline-SVG renderer.

Build-time dependencies: Python and Graphviz. Supported diagram forms are the
flowchart, flat state and sequence subsets used by the canonical Markdown.
No network, JavaScript, external fonts or remote assets are used.
"""
from pathlib import Path
import html
import re
import shutil
import subprocess
import textwrap

DOT_BINARY = shutil.which("dot")

def esc(v): return html.escape(str(v), quote=True)
def clean_label(v):
    v = str(v).strip()
    if len(v) >= 2 and v[0] == v[-1] == '"': v = v[1:-1]
    return v.replace('<br/>', '\n').replace('<br>', '\n')
def dot_label(v): return clean_label(v).replace('\\','\\\\').replace('"','\\"').replace('\n','\\n')
def title_and_lines(source):
    title = 'Diagram'; lines=[]
    for raw in source.splitlines():
        s=raw.strip()
        if s.startswith('%%'):
            m=re.match(r'%%\s*[Tt]itle:\s*(.+)',s)
            if m: title=m.group(1).strip()
            continue
        if s: lines.append(s)
    return title,lines

def svg_width(svg):
    m=re.search(r'<svg[^>]*\swidth="([0-9.]+)(pt|px)?"',svg)
    if not m: return 0
    n=float(m.group(1)); return n*1.333 if m.group(2)=='pt' else n

def diagram_wrap(title, svg, prefix):
    wide = svg_width(svg) > 1450
    title_id = prefix + '-title'
    # Graphviz emits a generic <title>G</title>; always replace it with the
    # subject-specific title and expose that title to assistive technology.
    title_tag = '<title id="' + esc(title_id) + '">' + esc(title) + '</title>'
    if re.search(r'<title\b[^>]*>.*?</title>', svg, re.S):
        svg = re.sub(r'<title\b[^>]*>.*?</title>', title_tag, svg, count=1, flags=re.S)
    else:
        svg = re.sub(r'(<svg\b[^>]*>)', r'\1' + title_tag, svg, count=1)
    if re.search(r'<svg\b[^>]*aria-labelledby="[^"]*"', svg):
        svg = re.sub(r'(<svg\b[^>]*?)aria-labelledby="[^"]*"', r'\1aria-labelledby="' + esc(title_id) + '"', svg, count=1)
    else:
        svg = re.sub(r'(<svg\b[^>]*?)role="img"', r'\1role="img" aria-labelledby="' + esc(title_id) + '"', svg, count=1)
    cls = 'diagram wide' if wide else 'diagram'
    help_text = 'Switch between fitting the page and natural size'
    return (f'<div class="diagram-shell"><input class="diagram-toggle" type="checkbox" id="{prefix}-toggle" aria-label="Toggle fit or natural size for {esc(title)} diagram">'
            f'<div class="{cls}"><div class="diagram-title"><span>{esc(title)}</span>'
            f'<label for="{prefix}-toggle" title="{esc(help_text)}">Fit / natural size</label></div>'
            f'<div class="diagram-viewport" tabindex="0" role="region" aria-label="{esc(title)} diagram viewport">{svg}</div></div></div>')

def render_dot(title, nodes, edges, direction, prefix, clusters=None):
    rankdir = 'LR' if direction == 'LR' else 'TB'
    clusters = clusters or {}
    dot = [f'digraph G {{ graph [bgcolor="white", pad="0.2", nodesep="0.45", ranksep="0.65", splines=spline, newrank=true, fontname="Arial", rankdir={rankdir}];',
           'node [shape=box, style="rounded,filled", fontname="Arial", fontsize=11, color="#94a3b8", fontcolor="#172033", fillcolor="#eff6ff", margin="0.12,0.08"];',
           'edge [color="#64748b", fontcolor="#475569", fontsize=9, fontname="Arial", arrowsize=0.7];']
    grouped = {}
    for nid,node in nodes.items(): grouped.setdefault(node.get('cluster'),[]).append(nid)
    def emit_node(nid):
        node=nodes[nid]; shape=node.get('shape','box'); style='filled' if shape=='point' else 'rounded,filled'
        attrs=[f'label="{dot_label(node["label"])}"',f'shape={shape}',f'style="{style}"',f'fillcolor="{node.get("fill","#eff6ff")}"',f'color="{node.get("stroke","#94a3b8")}"']
        if shape=='point': attrs.append('width=0.12')
        dot.append(f'{nid} [{", ".join(attrs)}];')
    for cluster,nids in grouped.items():
        if cluster and cluster in clusters:
            dot.append(f'subgraph cluster_{cluster} {{ label="{dot_label(clusters[cluster])}"; fontname="Arial"; fontsize=13; fontcolor="#102a43"; color="#cbd5e1"; style="rounded,dashed";')
            for nid in nids: emit_node(nid)
            dot.append('}')
        else:
            for nid in nids: emit_node(nid)
    for e in edges:
        attrs=[]
        if e.get('label'): attrs.append(f'label="{dot_label(e["label"])}"')
        attrs.append(f'color="{e.get("color","#2563eb")}"')
        if e.get('dash'): attrs.append('style=dashed')
        if e.get('width'): attrs.append(f'penwidth={e["width"]}')
        dot.append(f'{e["from"]} -> {e["to"]} [{", ".join(attrs)}];')
    dot.append('}')
    if DOT_BINARY is None:
        raise RuntimeError('Graphviz dot is required to render documentation diagrams')
    cp=subprocess.run([DOT_BINARY,'-Tsvg'],input='\n'.join(dot),text=True,capture_output=True,check=True)
    out=cp.stdout; out=out[out.index('<svg'):out.rindex('</svg>')+6]
    out=re.sub(r'(\bid=")([^"]+)(")',lambda m:m.group(1)+prefix+'-'+m.group(2)+m.group(3),out)
    out=re.sub(r'url\(#([^\)]+)\)',lambda m:'url(#'+prefix+'-'+m.group(1)+')',out)
    out=re.sub(r'((?:xlink:)?href=")#([^"]+)(")',lambda m:m.group(1)+'#'+prefix+'-'+m.group(2)+m.group(3),out)
    out=out.replace('<svg ',f'<svg class="diagram-svg" role="img" aria-label="{esc(title)}" ',1)
    return diagram_wrap(title,out,prefix)

NODE_RE = re.compile(r'^([A-Za-z_]\w*)\s*(\[.*\]|\{.*\})$')
def endpoint(text, nodes, cluster=None):
    text=text.strip()
    m=NODE_RE.match(text)
    if m:
        nid,wrapped=m.groups(); shape='diamond' if wrapped.startswith('{') else 'box'; label=wrapped[1:-1]
    else:
        m=re.match(r'^([A-Za-z_]\w*)$',text)
        if not m: raise ValueError(f'Unsupported endpoint: {text}')
        nid=m.group(1); shape=None; label=None
    if nid not in nodes: nodes[nid]={'label':nid,'shape':'box'}
    if label is not None:
        nodes[nid]['label']=clean_label(label); nodes[nid]['shape']=shape
    if cluster and 'cluster' not in nodes[nid]: nodes[nid]['cluster']=cluster
    return nid

def parse_flowchart(source,prefix):
    title,lines=title_and_lines(source); direction='TD'; nodes={}; edges=[]; classes={}; assignments={}; clusters={}; stack=[]
    for line in lines:
        if line.startswith('flowchart'):
            direction='LR' if line.split()[-1].upper()=='LR' else 'TD'; continue
        if line.startswith('subgraph '):
            rest=line[len('subgraph '):].strip(); m=re.match(r'^(\w+)\s*\[([^]]+)\]$',rest)
            if m: cid,label=m.groups()
            else: cid=rest; label=rest
            clusters[cid]=clean_label(label); stack.append(cid); continue
        if line=='end':
            if stack: stack.pop()
            continue
        cluster=stack[-1] if stack else None
        if line.startswith('classDef '):
            m=re.match(r'classDef\s+(\w+)\s+(.+?);?$',line); assert m,line
            name,body=m.groups(); style={}
            for item in body.split(','):
                if ':' in item:
                    k,v=item.split(':',1); style[k.strip()]=v.strip()
            classes[name]=style; continue
        if line.startswith('class '):
            m=re.match(r'class\s+([A-Za-z0-9_,]+)\s+(\w+);?$',line); assert m,line
            ids,name=m.groups()
            for nid in ids.split(','): assignments[nid]=name
            continue
        # Standalone node definition.
        if NODE_RE.match(line) and not re.search(r'(-->|==>|-\.)',line):
            endpoint(line,nodes,cluster); continue
        # Edge forms, including inline endpoint definitions and chains.
        edge_patterns=[
            (r'^(.*?)\s*-->\s*\|([^|]+)\|\s*(.*?)$','cpu'),
            (r'^(.*?)\s*==>\s*\|([^|]+)\|\s*(.*?)$','gpu'),
            (r'^(.*?)\s*-\.\s*(.*?)\s*\.->\s*(.*?)$','retire'),
            (r'^(.*?)\s*-->\s*(.*?)$','cpu'),
            (r'^(.*?)\s*==>\s*(.*?)$','gpu'),
            (r'^(.*?)\s*-\.->\s*(.*?)$','retire'),
        ]
        matched=False
        for pattern,kind in edge_patterns:
            m=re.match(pattern,line)
            if not m: continue
            groups=m.groups()
            if len(groups)==3:
                left,label,right=groups
            else:
                left,right=groups; label=''
            left=left.strip(); right=right.strip()
            # Support a simple chain by repeatedly splitting the right side.
            parts=[left]
            # Most collection diagrams have one edge per line; handle a chain conservatively.
            chain=re.split(r'\s*(?:-->|==>)\s*',right)
            if len(chain)>1 and all(re.match(r'^[A-Za-z_]\w*(\[.*\]|\{.*\})?$',x.strip()) for x in chain):
                parts += chain
            else: parts.append(right)
            # If left itself contains a chain, split it too.
            leftparts=re.split(r'\s*(?:-->|==>)\s*',left)
            if len(leftparts)>1: parts=leftparts+parts[1:]
            ids=[endpoint(x,nodes,cluster) for x in parts if x.strip()]
            for a,b in zip(ids,ids[1:]):
                edges.append({'from':a,'to':b,'label':clean_label(label) if len(ids)==2 else '', 'kind':kind})
            matched=True; break
        if matched: continue
        raise ValueError(f'Unsupported flowchart line: {line}')
    for nid,node in nodes.items():
        style=classes.get(assignments.get(nid,'cpu'),{})
        node['fill']=style.get('fill','#dbeafe'); node['stroke']=style.get('stroke','#2563eb')
    for e in edges:
        kind=e.pop('kind')
        if kind=='gpu': e.update(color='#d97706',width=2.0)
        elif kind=='retire': e.update(color='#7c3aed',dash=True)
        else: e.update(color='#2563eb')
    referenced={x for e in edges for x in (e['from'],e['to'])}; missing=referenced-set(nodes)
    if missing: raise ValueError(f'Missing nodes: {sorted(missing)}')
    return render_dot(title,nodes,edges,direction,prefix,clusters)

def parse_state(source,prefix):
    title,lines=title_and_lines(source); direction='TB'; nodes={}; edges=[]
    for line in lines:
        if line.startswith('stateDiagram'): continue
        if line.startswith('direction '): direction=line.split()[-1].upper(); continue
        m=re.match(r'^state\s+"([^"]+)"\s+as\s+(\w+)$',line)
        if m:
            label,nid=m.groups(); nodes[nid]={'label':label,'shape':'box'}; continue
        m=re.match(r'^\[\*\]\s*-->\s*(\w+)$',line)
        if m:
            target=m.group(1); nodes['__initial']={'label':'','shape':'point','fill':'#64748b','stroke':'#64748b'}; edges.append({'from':'__initial','to':target,'label':'','color':'#2563eb'}); continue
        m=re.match(r'^(\w+)\s*-->\s*\[\*\]$',line)
        if m:
            src=m.group(1); nodes['__final']={'label':'','shape':'point','fill':'#64748b','stroke':'#64748b'}; edges.append({'from':src,'to':'__final','label':'','color':'#2563eb'}); continue
        m=re.match(r'^(\w+)\s*-->\s*(\w+)(?::\s*(.+))?$',line)
        if m:
            src,dst,label=m.groups()
            for nid in (src,dst): nodes.setdefault(nid,{'label':nid,'shape':'box'})
            edges.append({'from':src,'to':dst,'label':label or '','color':'#2563eb'}); continue
        raise ValueError(f'Unsupported state line: {line}')
    for nid,node in nodes.items():
        if node.get('shape')!='point': node.setdefault('fill','#dbeafe'); node.setdefault('stroke','#2563eb')
    return render_dot(title,nodes,edges,direction,prefix)

def sequence_svg(participants,messages,title,prefix):
    layout_width=max(1500,len(participants)*235+100); right_extra=0; last=len(participants)-1
    for sender,receiver,label,kind in messages:
        if kind!='note' and sender==receiver==last:
            lines=textwrap.wrap(label,width=48) or ['']; required=68+max(len(x) for x in lines)*8+35; right_extra=max(right_extra,required-120)
    width=layout_width+max(0,right_extra); xs=[120+i*((layout_width-240)/max(1,len(participants)-1)) for i in range(len(participants))]
    top=105; rows=[]; y=top
    for msg in messages:
        lines=textwrap.wrap(msg[2],width=120 if msg[3]=='note' else 48) or ['']; h=max(54,22*len(lines)+26); rows.append((y,h,lines,msg)); y+=h
    height=y+70; title_id=prefix+'-svg-title'
    out=[f'<svg class="diagram-svg" xmlns="http://www.w3.org/2000/svg" width="{width}" height="{height}" viewBox="0 0 {width} {height}" role="img" aria-label="{esc(title)}" aria-labelledby="{title_id}">',f'<title id="{title_id}">{esc(title)}</title>','<defs>']
    for name,color in [('cpu','#2563eb'),('gpu','#d97706'),('wl','#059669'),('retire','#7c3aed')]: out.append(f'<marker id="{prefix}-{name}" markerWidth="9" markerHeight="9" refX="8" refY="3" orient="auto"><path d="M0,0 L0,6 L9,3 z" fill="{color}"/></marker>')
    out.append('</defs><rect width="100%" height="100%" fill="white"/>')
    out.append(f'<text x="30" y="28" font-family="Arial" font-size="17" font-weight="700" fill="#102a43">{esc(title)}</text>')
    out.append('<text x="30" y="52" font-family="Arial" font-size="12" fill="#2563eb">CPU blue</text><text x="125" y="52" font-family="Arial" font-size="12" fill="#d97706">GPU orange</text><text x="225" y="52" font-family="Arial" font-size="12" fill="#059669">Wayland green</text><text x="355" y="52" font-family="Arial" font-size="12" fill="#7c3aed">async / retirement purple</text>')
    colors=['#dbeafe','#e0e7ff','#ffedd5','#fef3c7','#d1fae5','#ede9fe','#f1f5f9','#fce7f3']
    for i,(x,name) in enumerate(zip(xs,participants)):
        lines=textwrap.wrap(name,width=24); bh=max(48,17*len(lines)+18)
        out.append(f'<rect x="{x-92:.1f}" y="66" width="184" height="{bh}" rx="7" fill="{colors[i%len(colors)]}" stroke="#94a3b8"/>')
        for j,line in enumerate(lines): out.append(f'<text x="{x:.1f}" y="{86+j*17}" text-anchor="middle" font-family="Arial" font-size="12" font-weight="600" fill="#172033">{esc(line)}</text>')
        out.append(f'<line x1="{x:.1f}" y1="{66+bh}" x2="{x:.1f}" y2="{height-25}" stroke="#cbd5e1" stroke-dasharray="4 4"/>')
    kinds={'cpu':('#2563eb',''),'gpu':('#d97706',''),'wl':('#059669','5 3'),'retire':('#7c3aed','2 3')}
    for y,rh,lines,msg in rows:
        sender,receiver,label,kind=msg
        if kind=='note':
            scope_end=label.startswith('END:')
            fill=('#ecfdf5' if scope_end else '#fff7ed' if label.startswith(('ALT:','ELSE:')) else '#f8fafc')
            out.append(f'<rect x="25" y="{y}" width="{width-50}" height="{rh-8}" fill="{fill}" stroke="#cbd5e1"/>')
            for j,line in enumerate(lines): out.append(f'<text x="40" y="{y+20+j*16}" font-family="Arial" font-size="12" font-style="{"normal" if scope_end else "italic"}" font-weight="{"700" if scope_end else "400"}" fill="{"#047857" if scope_end else "#475569"}">{esc(line)}</text>')
            continue
        color,dash=kinds[kind]; marker=f'url(#{prefix}-{kind})'; yy=y+rh-18
        if sender==receiver:
            x=xs[sender]; out.append(f'<path d="M{x:.1f},{yy} h58 v16 h-58" fill="none" stroke="{color}" stroke-width="1.5" stroke-dasharray="{dash}" marker-end="{marker}"/>'); tx=x+68; anchor='start'
        else:
            x1,x2=xs[sender],xs[receiver]; out.append(f'<line x1="{x1:.1f}" y1="{yy}" x2="{x2:.1f}" y2="{yy}" stroke="{color}" stroke-width="1.5" stroke-dasharray="{dash}" marker-end="{marker}"/>'); tx=(x1+x2)/2; anchor='middle'
        for j,line in enumerate(lines): out.append(f'<text x="{tx:.1f}" y="{y+17+j*16}" text-anchor="{anchor}" font-family="Arial" font-size="12" fill="#172033">{esc(line)}</text>')
    out.append('</svg>'); return diagram_wrap(title,''.join(out),prefix)

def parse_sequence(source,prefix):
    title,lines=title_and_lines(source); participants=[]; aliases={}; messages=[]; scopes=[]
    for line in lines:
        if line.startswith('sequenceDiagram') or line.startswith('autonumber'): continue
        if line=='end':
            if not scopes: raise ValueError('Unexpected sequence end')
            messages.append((0,0,'END: '+scopes.pop()+' scope closed','note')); continue
        m=re.match(r'^(?:participant|actor)\s+(\w+)\s+as\s+(.+)$',line)
        if m:
            alias,name=m.groups(); aliases[alias]=name; participants.append(name); continue
        m=re.match(r'^Note over\s+(\w+)(?:\s*,\s*(\w+))?\s*:\s*(.+)$',line)
        if m:
            messages.append((0,0,'NOTE: '+m.group(3),'note')); continue
        m=re.match(r'^(par|and|alt|else)\b\s*(.*)$',line)
        if m:
            key,rest=m.groups()
            if key in ('par','alt'): scopes.append(key)
            messages.append((0,0,key.upper()+(': '+rest if rest else ''),'note')); continue
        m=re.match(r'^(\w+)\s*(->>|-->>)\s*(\w+)\s*:\s*(.+)$',line)
        if m:
            src,arrow,dst,label=m.groups()
            if src not in aliases or dst not in aliases: raise ValueError(f'Unknown sequence participant: {line}')
            sender=list(aliases).index(src); receiver=list(aliases).index(dst); kind='retire' if arrow=='-->>' else 'cpu'
            if label.startswith('GPU:'): kind='gpu'
            elif label.startswith('Wayland:'): kind='wl'
            elif label.startswith('Retire:'): kind='retire'
            messages.append((sender,receiver,label,kind)); continue
        raise ValueError(f'Unsupported sequence line: {line}')
    if scopes: raise ValueError(f'Unclosed sequence scopes: {scopes}')
    if not participants: raise ValueError('Sequence has no participants')
    return sequence_svg(participants,messages,title,prefix)

def render_mermaid(source,prefix):
    stripped='\n'.join(line for line in source.splitlines() if not line.strip().startswith('%%')).lstrip()
    if stripped.startswith('flowchart'): return parse_flowchart(source,prefix)
    if stripped.startswith('stateDiagram'): return parse_state(source,prefix)
    if stripped.startswith('sequenceDiagram'): return parse_sequence(source,prefix)
    raise ValueError('Unsupported Mermaid diagram type')

