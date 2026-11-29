// Builds a synthetic GMS 1.4 (bytecode 16) data.win from manifest.json + page*.png.
// Run: UndertaleModCli load blank.win -s build_testwin.csx -o test.win
// The manifest directory is taken from the TESTDATA_DIR environment variable.
using System;
using System.IO;
using System.Linq;
using System.Collections.Generic;
using System.Text.Json;
using UndertaleModLib.Models;
using UndertaleModLib.Util;

string dir = Environment.GetEnvironmentVariable("TESTDATA_DIR");
if (string.IsNullOrEmpty(dir)) throw new Exception("set TESTDATA_DIR");
var doc = JsonDocument.Parse(File.ReadAllText(Path.Combine(dir, "manifest.json"))).RootElement;

// ---- texture pages
var pages = new List<UndertaleEmbeddedTexture>();
int pi = 0;
foreach (var p in doc.GetProperty("pages").EnumerateArray())
{
    var t = new UndertaleEmbeddedTexture();
    t.Name = new UndertaleString($"Texture {pi++}");
    t.TextureData.Image = GMImage.FromPng(File.ReadAllBytes(Path.Combine(dir, p.GetProperty("file").GetString())), true);
    Data.EmbeddedTextures.Add(t);
    pages.Add(t);
}

// ---- texture page items
var tpags = new List<UndertaleTexturePageItem>();
int ti = 0;
foreach (var j in doc.GetProperty("tpags").EnumerateArray())
{
    var it = new UndertaleTexturePageItem();
    it.Name = new UndertaleString($"PageItem {ti++}");
    it.SourceX = (ushort)j.GetProperty("sx").GetInt32();
    it.SourceY = (ushort)j.GetProperty("sy").GetInt32();
    it.SourceWidth = (ushort)j.GetProperty("sw").GetInt32();
    it.SourceHeight = (ushort)j.GetProperty("sh").GetInt32();
    it.TargetX = (ushort)j.GetProperty("tx").GetInt32();
    it.TargetY = (ushort)j.GetProperty("ty").GetInt32();
    it.TargetWidth = (ushort)j.GetProperty("tw").GetInt32();
    it.TargetHeight = (ushort)j.GetProperty("th").GetInt32();
    it.BoundingWidth = (ushort)j.GetProperty("bw").GetInt32();
    it.BoundingHeight = (ushort)j.GetProperty("bh").GetInt32();
    it.TexturePage = pages[j.GetProperty("page").GetInt32()];
    Data.TexturePageItems.Add(it);
    tpags.Add(it);
}

// ---- sprites
var sprites = new Dictionary<string, UndertaleSprite>();
foreach (var j in doc.GetProperty("sprites").EnumerateArray())
{
    var s = new UndertaleSprite();
    string name = j.GetProperty("name").GetString();
    s.Name = Data.Strings.MakeString(name);
    s.Width = (uint)j.GetProperty("w").GetInt32();
    s.Height = (uint)j.GetProperty("h").GetInt32();
    s.MarginLeft = 0; s.MarginTop = 0;
    s.MarginRight = (int)s.Width - 1; s.MarginBottom = (int)s.Height - 1;
    s.OriginX = j.GetProperty("ox").GetInt32();
    s.OriginY = j.GetProperty("oy").GetInt32();
    foreach (var f in j.GetProperty("frames").EnumerateArray())
    {
        var e = new UndertaleSprite.TextureEntry();
        e.Texture = tpags[f.GetInt32()];
        s.Textures.Add(e);
    }
    Data.Sprites.Add(s);
    sprites[name] = s;
}

// ---- backgrounds
var bgs = new Dictionary<string, UndertaleBackground>();
foreach (var j in doc.GetProperty("backgrounds").EnumerateArray())
{
    var b = new UndertaleBackground();
    string name = j.GetProperty("name").GetString();
    b.Name = Data.Strings.MakeString(name);
    b.Texture = tpags[j.GetProperty("tpag").GetInt32()];
    Data.Backgrounds.Add(b);
    bgs[name] = b;
}

// ---- objects
var objs = new Dictionary<string, UndertaleGameObject>();
foreach (var j in doc.GetProperty("objects").EnumerateArray())
{
    var o = new UndertaleGameObject();
    string name = j.GetProperty("name").GetString();
    o.Name = Data.Strings.MakeString(name);
    o.Sprite = sprites[j.GetProperty("sprite").GetString()];
    o.Visible = true;
    Data.GameObjects.Add(o);
    objs[name] = o;
}

// ---- rooms (the blank file's default room is kept as room 0)
uint nextInst = 100000, nextTile = 10000000;
foreach (var j in doc.GetProperty("rooms").EnumerateArray())
{
    var r = new UndertaleRoom();
    r.Name = Data.Strings.MakeString(j.GetProperty("name").GetString());
    r.Caption = Data.Strings.MakeString("");
    r.Width = (uint)j.GetProperty("w").GetInt32();
    r.Height = (uint)j.GetProperty("h").GetInt32();
    var bgName = j.GetProperty("bg");
    if (bgName.ValueKind == JsonValueKind.String)
    {
        r.Backgrounds[0].BackgroundDefinition = bgs[bgName.GetString()];
        r.Backgrounds[0].Enabled = true;
    }
    foreach (var t in j.GetProperty("tiles").EnumerateArray())
    {
        var tile = new UndertaleRoom.Tile();
        tile.BackgroundDefinition = bgs[t.GetProperty("bg").GetString()];
        tile.SourceX = t.GetProperty("sx").GetInt32();
        tile.SourceY = t.GetProperty("sy").GetInt32();
        tile.Width = (uint)t.GetProperty("w").GetInt32();
        tile.Height = (uint)t.GetProperty("h").GetInt32();
        tile.X = t.GetProperty("x").GetInt32();
        tile.Y = t.GetProperty("y").GetInt32();
        tile.InstanceID = nextTile++;
        r.Tiles.Add(tile);
    }
    foreach (var g in j.GetProperty("inst").EnumerateArray())
    {
        var inst = new UndertaleRoom.GameObject();
        inst.ObjectDefinition = objs[g.GetProperty("obj").GetString()];
        inst.X = g.GetProperty("x").GetInt32();
        inst.Y = g.GetProperty("y").GetInt32();
        inst.InstanceID = nextInst++;
        r.GameObjects.Add(inst);
    }
    Data.Rooms.Add(r);
    Data.GeneralInfo.RoomOrder.Add(new UndertaleResourceById<UndertaleRoom, UndertaleChunkROOM>(r));
}

ScriptMessage($"built: {pages.Count} pages, {tpags.Count} tpags, {sprites.Count} sprites, {bgs.Count} bgs, {objs.Count} objects, {Data.Rooms.Count} rooms");
