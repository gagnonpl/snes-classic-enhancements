#!/usr/bin/env python3
"""Prepare the temporary controller UI from a local supported SNES Classic resource dump."""
import argparse, copy, hashlib, json, pathlib, shutil, struct, uuid
p=argparse.ArgumentParser()
p.add_argument("stock", type=pathlib.Path, help="directory containing init.json and resources/")
p.add_argument("output", type=pathlib.Path)
p.add_argument("--icon", type=pathlib.Path,
               help="original 24x24 PNG (default: choose by stock UI region)")
a=p.parse_args()
# The scene and menu scripts are identical; init/dependencies vary by region.
profiles = {
    "b1835de274cae8465996916f09ed1f93": ("snes-usa", "a2c8d5885ba7d650300aae9d4f8d9695"), # USA 2.0.13/14
    "008f604320373287bfb86ce2aa391fa7": ("snes-usa", "a2c8d5885ba7d650300aae9d4f8d9695"), # USA 2.0.7
    "4e73933783cb0513abf6f1dea635ba3f": ("snes-eur", "a2c8d5885ba7d650300aae9d4f8d9695"), # EUR 2.0.14
    "fe4671569ab21bcd6826a130e970462b": ("snes-eur", "a2c8d5885ba7d650300aae9d4f8d9695"), # EUR 2.0.7
    "ad7be206b07f14a1051510c41bbac3c8": ("shvc", "539f2cc6757e388cfd1de29196aacffb"), # SHVC 2.0.12
}
init_hash=hashlib.md5((a.stock/"init.json").read_bytes()).hexdigest()
if init_hash not in profiles:
    p.error("Unsupported stock init.json: "+init_hash)
region, dependencies_hash = profiles[init_hash]
expected={
    "init.json":init_hash,
    "dependencies.json":dependencies_hash,
    "resources/defaultscene.scn":"c69cce6da91495e50367848f54e33fb3",
    "resources/scripts/sys_menubaru.lua":"08ed965449efc38fbf25492860f5a42f",
}
for path,md5 in expected.items():
    if hashlib.md5((a.stock/path).read_bytes()).hexdigest()!=md5:
        p.error("Unsupported stock resource: "+path)
# The developer dump is identified by its init.json checksum because the
# source directory or extracted archive need not be named after the region.
icon_path = a.icon or pathlib.Path(__file__).with_name(
    "controller-icon.png" if region == "snes-usa" else "controller-icon-eur.png")
try:
    icon_bytes=icon_path.read_bytes()
except OSError as e:
    p.error(str(e))
if (len(icon_bytes)<33 or icon_bytes[:16]!=b"\x89PNG\r\n\x1a\n\x00\x00\x00\x0dIHDR"
        or struct.unpack(">II",icon_bytes[16:24])!=(24,24)):
    p.error("Controller icon must be a 24x24 PNG: "+str(icon_path))
serial = 0
def uid():
    global serial
    serial += 1
    return str(uuid.uuid5(uuid.NAMESPACE_URL, "snes-classic-enhancements/controller-scene/" + str(serial)))
def child(parent, name):
    matches = [n for n in parent["children"] if n["name"] == name]
    if len(matches) != 1:
        raise ValueError(f"Expected one {name} in {parent['name']}")
    return matches[0]


def walk(node):
    yield node
    for c in node.get("children",[]):yield from walk(c)
def rekey(node):
    # Remap both node and component IDs and link references inside the cloned node.
    ids={}
    for n in walk(node):
        ids[n["id"]]=uid()
        for c in n.get("components",[]):ids[c["id"]]=uid()
    def visit(o):
        if isinstance(o,dict):return {k:visit(v) for k,v in o.items()}
        if isinstance(o,list):return [visit(v) for v in o]
        if isinstance(o,str):return ids.get(o,o)
        return o
    return visit(node)
def node(name,x=0,y=0,z=0,enabled=True):
    return dict(id=uid(), name=name, transform=[1,0,x,0,1,y],enabled=enabled,
                zIndex=z,visible=True,color=[1,1,1,1],category=0,
                components=[],children=[],scriptType="WorldNode",properties={})
atlas="ff9fb46c-ad68-46f6-9e87-7108e2080773."
# Stable, separate texture and sprite IDs, not part of the stock atlas.
icon_texture_id=str(uuid.uuid5(uuid.NAMESPACE_URL,"snes-classic-enhancements/controller-icon"))
icon_sheet_id="sheet_"+icon_texture_id
icon_sprite_id=icon_texture_id+".controller-icon.png"
icon_texture_path="/sprites/controller-icon.png"
icon_sheet_path="/sprites/controller-icon.json"
def rect(name,x,y,w,h,color,z):
    n=node(name,x,y,z)
    n["components"]=[dict(type="SpriteComponent",scriptType="SpriteComponent",
       blendMode=0,color=color,enabled=True,hFlip=False,id=uid(),magFilterMode=0,
       minFilterMode=0,spriteId=atlas+"cmn_square.png",vFlip=False,
       properties={},viewDepth=0,visible=True,layer=0,size=[w,h])]
    return n
def label(name,x,y,font,txt="",color=None,scale=1.0):
    n=node(name,x,y,3)
    n["transform"][0]=n["transform"][4]=scale
    n["components"]=[dict(type="LabelComponent",scriptType="LabelComponent",
       alignment="Left",blendMode=1,color=color or [1,1,1,1],enabled=True,fontResource=font,
       gradientcolorbottom=[1,1,1,1],gradientcolortop=[1,1,1,1],has_shadow=False,
       horizontalAnchor="Left",id=uid(),magFilterMode=1,minFilterMode=1,monospaced=False,
       shadowcolor=[0,0,0,1],shadowoffsetx=2,shadowoffsety=-2,text=txt,properties={},
       verticalAnchor="Center",viewDepth=0,visible=True,wordWrap=False,wrapWidth=1000,layer=0)]
    return n
# The small/medium system fonts omit some glyphs used by custom text.
# The title font is also used for dynamically supplied game titles.
titlefont="2caec4ba-f81b-49fb-ad43-d668523c52b7"
scene=json.loads((a.stock/"resources/defaultscene.scn").read_text())
root=scene["rootWorldNode"]
bar=child(child(child(root,"homemenu"),"elements"),"menubar_upper")
elems=child(bar,"elements")
new=rekey(copy.deepcopy(child(elems,"sys_menubar_cm5")))
new["name"]="controller_config"
new["transform"][2]=240
for n in elems["children"]:n["transform"][2]-=48
# Use the separately registered user-provided icon.
icon=child(child(new,"button"),"btn_icon")["components"][0]
icon["spriteId"]=icon_sprite_id
icon["size"]=[72,72]
for n in walk(new):
    for c in n["components"]:
        if c["type"]=="LabelComponent":
            c["text"]="Controllers"
elems["children"].append(new)
child(child(bar,"menubar"),"menubar_btn_nes")["components"][0]["size"][0]=576
# The Japanese menu has four stock icons, with its own background.
# Extend its right edge by one 96-pixel icon position; keep its left edge.
hvc_background=child(child(bar,"menubar"),"menubar_btn_hvc")
hvc_background["components"][0]["size"][0]=480
hvc_background["transform"][2]=48
# Extend the native UI with its own local theme primitives. The frame is
# assembled by the installed UI's existing sprite nodes, not shipped assets.
# No stock script, behavior, or option controls are copied into this panel.
panel=node("controller_config_panel",z=250,enabled=False)
frame=rekey(copy.deepcopy(child(child(root,"option_settings"),"wdw")))
frame["name"]="controller_frame"
frame["children"]=[n for n in frame["children"] if n["name"]!="centerline_2"]
frame["zIndex"]=2

def sprite(name,x,y,w,h,sprite_name,z):
    n=rect(name,x,y,w,h,[1,1,1,1],z)
    n["components"][0]["spriteId"]=atlas+sprite_name
    return n

panel["children"]=[
    rect("background",0,0,1280,720,[0,0,0,1],0),
    frame,
    rect("header_icon",-510,285,72,72,[1,1,1,1],3),
    label("header",-465,285,titlefont,"Controllers",scale=1.0),
    label("hint",-505,216,titlefont,"",scale=0.60),
    label("status",-505,-222,titlefont,"",[0.62,0.84,1,1],scale=0.60),
]
child(panel,"header_icon")["components"][0]["spriteId"]=icon_sprite_id
# Use the known local sprite IDs (including the wide START glyph) in
# our own header groups. Keep dynamic text on the proven title font;
# some glyphs are absent in the small localized fonts.
def hud(name,items):
    n=node(name,0,0,4,enabled=False)
    for i,(x,asset,w,h,txt) in enumerate(items,1):
        n["children"].append(sprite("glyph"+str(i),x-640,285,w,h,asset,1))
        n["children"].append(label("legend"+str(i),x-640+w/2+6,285,titlefont,txt,scale=0.55))
    return n

dpad="Icon_direction_Lengthwise_light.png"
b="icon_B_light.png"
a_button="icon_A_light.png"
start="icon_start_light.png"
panel["children"] += [
    hud("hud_home",[(886,dpad,36,36,"Select"),(1014,b,36,36,"Back"),(1130,a_button,36,36,"OK")]),
    hud("hud_map",[(741,dpad,36,36,"Select"),(864,start,63,22.5,"Clear"),
                   (1002,b,36,36,"Back"),(1100,a_button,36,36,"Assign")]),
    hud("hud_test",[(1030,b,36,36,"Hold to return")]),
]

# The stock settings buttons show the cursor by enabling their parent;
# this animated sprite is looped and needs no explicit Lua playback.
# Preserve its local sprite-animation resource reference and 3x scale.
stock_settings=child(root,"option_settings")
cursor_template=child(child(child(child(child(stock_settings,"elements"),
                                      "display_option"),"elements"),"setting0"),"cursor")
for i in range(1,11):
    y=171-(i-1)*39
    highlight=sprite("highlight"+str(i),0,y,1008,36,"cursor_option.png",2)
    highlight["enabled"]=False
    cursor=rekey(copy.deepcopy(cursor_template))
    cursor["name"]="selection_arrow"
    cursor["transform"][2]=-537
    cursor["transform"][5]=0
    cursor["zIndex"]=1
    highlight["children"].append(cursor)
    panel["children"].append(highlight)
    panel["children"].append(label("line"+str(i),-476,y,titlefont,scale=0.78))
root["children"].append(panel)
init=json.loads((a.stock/"init.json").read_text())
init["luaScripts"].append("/scripts/controller_config.lua")
# A normal one-sprite resource sheet, with its own PNG and manifest records.
# No changes to packed.png or packed.json.
dependencies=json.loads((a.stock/"dependencies.json").read_text())
resources=dependencies["resources"]
resource_ids={r["id"] for r in resources}
assert not resource_ids.intersection({icon_texture_id,icon_sheet_id,icon_sprite_id})
assert not any(r.get("path") in {icon_texture_path,icon_sheet_path} for r in resources)
group=max(int(r["groupId"]) for r in resources)
sprite_content=dict(textureId=icon_texture_id,textureFrame=[0,0,24,24],pivot=[12,12])
resources.extend([
    dict(id=icon_texture_id,type="TextureResource",path=icon_texture_path,groupId=str(group+1)),
    dict(id=icon_sheet_id,type="SpriteSheet",dependencies=[dict(id=icon_texture_id,refCount=1)],
         path=icon_sheet_path,groupId=str(group+2)),
    dict(id=icon_sprite_id,type="SpriteResource",dependencies=[dict(id=icon_texture_id,refCount=1)],
         content=json.dumps(sprite_content,separators=(",",":")),contentType=1,groupId=str(group+3)),
])
scene_resource=next(r for r in resources if r.get("path")=="/defaultscene.scn")
scene_resource["dependencies"].extend([dict(id=icon_texture_id,refCount=2),
                                       dict(id=icon_sprite_id,refCount=2)])
sheet=dict(texture=dict(id=icon_texture_id,width=24,height=24),
           sprites={"controller-icon.png":dict(textureFrame=[0,0,24,24],pivot=[12,12],
                                                sourceSize=[24,24],sourceOffset=[0,0])})
deps=scene_resource["dependencies"]
declared={d["id"] for d in deps}
for n in walk(root):
    for c in n.get("components",[]):
        if c.get("spriteId") and c["spriteId"] not in declared:
            p.error("Missing sprite dependency: "+c["spriteId"])
a.output.mkdir(parents=True,exist_ok=True)
(a.output/"dependencies.json").write_text(json.dumps(dependencies,separators=(",",":")))
(a.output/"controller-icon.json").write_text(json.dumps(sheet,separators=(",",":")))
(a.output/"controller-icon.png").write_bytes(icon_bytes)
(a.output/"init.json").write_text(json.dumps(init,separators=(",",":")))
(a.output/"defaultscene.scn").write_text(json.dumps(scene,separators=(",",":")))
(a.output/"stock.md5").write_text("".join(f"{md5}  {path}\n" for path,md5 in expected.items()))
for name in ("controller_config.lua","install.sh"):
    shutil.copy2(pathlib.Path(__file__).with_name(name),a.output/name)
print("Prepared",a.output)
