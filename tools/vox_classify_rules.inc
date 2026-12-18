/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Authoritative protocol-47 classification rules. Used on the host by
 * mkvoxclass.py; the board reads the equivalent generated table. */
unsigned vw_detail_code(unsigned word)
{
    unsigned id = word >> 4, shape = block_shape(word);
    if (shape) return shape;
    if (id >= 8 && id <= 11) return id < 10 ? VR_LIQUID_WATER : VR_LIQUID_LAVA;
    if (id == 85 || (id >= 188 && id <= 192)) return VD_FENCE_WOOD;
    if (id == 113) return VD_FENCE_NETHER;
    unsigned meta = word & 15;
    if (id == 107 || (id >= 183 && id <= 187)) return VD_GATE + (meta & 1) + ((meta & 4) >> 1);
    if (id == 101) return VD_BARS;
    if (id == 102 || id == 160) return id == 102 ? VD_PANE : VD_TINT_PANE;
    if (id == 64 || id == 71 || (id >= 193 && id <= 197)) return VD_DOOR + (meta & 8 ? 8 + (meta & 1) : meta);
    if (id == 96 || id == 167) return VD_TRAP + (meta & 4 ? 2 + (meta & 3) : meta >> 3);
    if (id == 78) return VD_SNOW + (meta & 7);
    if (id == 171) return VD_CARPET;
    if (id == 27 || id == 28 || id == 66 || id == 157) {
        unsigned rail = id == 66 ? meta : meta & 7;
        return rail >= 2 && rail <= 5 ? VD_SLOPE_RAIL + rail - 2 : VD_RAIL;
    }
    if (id == 70 || id == 72 || id == 147 || id == 148) return VD_PLATE;
    switch (id) {
    case 50: case 75: case 76:
        return (id == 50 ? VD_TORCH : id == 76 ? VD_TORCH_RED : VD_TORCH_OFF) +
               (meta >= 1 && meta <= 5 ? meta - 1 : 4);
    case 55: return meta ? VD_WIRE_ON : VD_WIRE;
    case 69: case 77: case 143: {
        unsigned mount = meta & 7;
        /* Levers have a second floor/ceiling axis; this silhouette keeps
         * the attachment face but not the handle's perpendicular twist. */
        if (mount > 5) mount = mount == 7 ? 0 : 5;
        return (meta & 8 ? VD_SWITCH_ON : VD_SWITCH) + mount;
    }
    case 26: return VD_BED;
    case 54: case 146:
        return meta >= 2 && meta <= 5 ? VD_DOUBLE_CHEST + meta - 2 + (id == 146 ? 4 : 0) : VD_CHEST;
    case 130: return VD_CHEST;        /* Ender chest never joins */
    case 59: case 104: case 105: case 115: case 141: case 142: return VD_CROP;
    case 65: return meta >= 2 && meta <= 5 ? VD_LADDER + meta - 2 : 0;
    case 81: return VD_CACTUS;
    case 92: return VD_CAKE + (meta <= 6 ? meta : 6);
    case 111: return VD_LILY;
    case 151: case 178: return VD_SENSOR;
    }
    /* Full-cube variants use the original O(1) base lookup. Only
     * unmatched IDs consult the new sorted catalogue. */
    unsigned material = vr_material_state(word);
    if (material || id < 6 || id > 177 || id == 36) return material;
    unsigned lo = 0, hi = sizeof vx_ids;
    while (lo < hi) {
        unsigned mid = (lo + hi) >> 1;
        if (id > vx_ids[mid]) lo = mid + 1;
        else if (id < vx_ids[mid]) hi = mid;
        else {
            unsigned d = VD_EXTRA + 1 + mid;
            if (d == VD_ID_90 && (meta & 3) == 2) return VD_PORTAL_TURN;
            if ((d == VD_ID_68 || d == VD_ID_177) && meta >= 3 && meta <= 5)
                return (d == VD_ID_68 ? VD_SIGN_TURN : VD_BANNER_TURN) + meta - 3;
            if (d == VD_ID_145 && (meta & 1)) return VD_ANVIL_TURN;
            if (d == VD_ID_60 && meta) return VD_WET_FARMLAND;
            if (d == VD_ID_139 && (meta & 1)) return VD_MOSSY_WALL;
            if (d == VD_ID_149 && (meta & 8)) d = VD_ID_150;
            if ((d >= VD_ID_93 && d <= VD_ID_94) || (d >= VD_ID_149 && d <= VD_ID_150)) {
                unsigned a = meta & 3;
                if (a) return VD_EXTRA_STATE + 4 * (d >= VD_ID_149 ? d - VD_ID_149 + 2 : d - VD_ID_93) + a;
            }
            for (unsigned i = 0; i + 1 < sizeof turns / sizeof turns[0]; ++i) {
                if (turns[i][1] != d - VD_EXTRA) continue;
                unsigned m = (meta & turns[i][2]) - turns[i][3];
                if (i == 1 || i == 2) m = ((m + 1) >> 1) & 7;
                if (m < (unsigned)turns[i + 1][0] - turns[i][0])
                    return VD_VINE_FACES + turns[i][0] + m;
                break;
            }
            return d;
        }
    }
    return 0;
}
