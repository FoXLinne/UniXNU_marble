"""Display geometry shared by payload and wallpaper resources."""
import math
from pathlib import Path
import tomllib

DEVICE = Path(__file__).resolve().parents[1]


def display_geometry():
    display = tomllib.loads((DEVICE / 'profiles/marble-display.toml').read_text())['display']
    display['pixels_per_inch'] = round(25.4 * math.hypot(display['width_pixels'], display['height_pixels']) /
                                      math.hypot(display['width_mm'], display['height_mm']))
    return display



def display_layout():
    display = display_geometry()
    layout = tomllib.loads((DEVICE / 'profiles/marble-display.toml').read_text())['layout']
    native_scale = layout['standard_width_pixels'] / layout['logical_width']
    return dict(layout, point_scale=native_scale, artwork_scale=display['scale'], logical_zoom=1.0,
                logical_height=layout['standard_height_pixels'] / display['scale'],
                compositor_size=[layout['standard_width_pixels'], layout['standard_height_pixels']],
                native_points_scale=native_scale)
