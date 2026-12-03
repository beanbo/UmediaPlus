import QtQuick
import App

// Lucide-style stroke/fill icons (24x24 viewBox): name -> { d: <svg path>, fill: <bool> } (Theme.glyphs).
// Recolorable via `color`; `size` is the box, `stroke` the line width in units of the 24-unit box.
//
// A GlyphIcon (src/GlyphIcon.*) since 04.11.2026: each (name, colour, stroke, size in device pixels) is drawn once
// per process, antialiased, and shown as a texture — one item, nothing under it. It used to be a Shape with
// the curve renderer and a PathSvg (the curve renderer for its antialiasing: the Android/TV surface is not
// multisampled), and every icon parsed its path and built its curve geometry on the GUI thread — on the TV
// that showed up inside the stalls of the screens that create many icons (posters, YouTube cards, the players).
// The raster is made at the pixels the icon really covers (the 1920×1080 stage is scaled to the panel), so it
// is as crisp as the curve renderer made it.
GlyphIcon {
    color: Theme.text1
}
