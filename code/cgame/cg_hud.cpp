/*
===========================================================================
Copyright (C) 2013 - 2015, OpenJK contributors

This file is part of the OpenJK source code.

OpenJK is free software; you can redistribute it and/or modify it
under the terms of the GNU General Public License version 2 as
published by the Free Software Foundation.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; if not, see <http://www.gnu.org/licenses/>.
===========================================================================
*/

/*
===============================================================================
JKEnhanced HUD

On when ui/hud.menu has a menu named "hud" (and cg_hudFiles isn't the simple HUD). Without it the
stock HUD (CG_DrawHUD) runs as before.

Menus, all optional except "hud", all visible 0 (the code paints them):
  hud          always
  hud_saber    while the saber is in hand
  hud_gun      while any other weapon is in hand (not fists)
  hud_boss     while the boss bar shows
  hud_stealth  while the visibility meter shows (crouched)
Items with visible 1 are painted as they are (frames, labels, art). Items with visible 0 are
placeholders: the code draws into them. A placeholder can sit in any of the menus; one in
hud_saber only shows with the saber, and so on. A placeholder that isn't anywhere gets a
built-in place (icons, status), except numbers: a *_num or ammo_num that isn't placed isn't drawn.

Use virtualSize (2560 1440) and anchors: the rects come back already fitted to the screen.

Meters (health, shield, force, heat). Every layer is optional and drawn only if its item has art
(a background image or shader); no art, no layer. Draw order, back to front:
  <name>_back     the empty track or frame
  <name>_tic1..8  segments: however many exist split the value, tic1 fills first, a part-full
                  tic fades (the stock look)
  <name>_trail    lost value, lingering: after a drop it holds a moment, then drains to the bar
  <name>_bar      the fill. `special N` on it splits the back, trail, bar and flash into N
                  segments with gaps.
  <name>_flash    over the fill, fading out just after a drop (a hit flash)
  <name>_edge     a sprite riding the fill's edge (its rect gives only the size); brighter for
                  a moment when the value rises or drops
  <name>_over     glass or frame on top
  <name>_num      the number: centred in the rect, its height sets the text size, forecolor,
                  `font N` or `font "name"` picks the font (default: the small font)
A wide back / trail / bar / flash is drawn as a rounded pill (Hud_Pill): the art's outer quarters
are the round ends and keep their shape, the middle stretches, and a part-full piece shrinks with
its round end (shorter than it is tall: the round shape, faded). Keep segments wider than tall.
A tall rect fills bottom up, cropped.
The fill eases to new values (quick down, slower up; timings are the cg_hud* cvars). forecolor tints each layer; for a tint
or fade from code (low health pulse, Force short flash) the shader needs rgbGen / alphaGen vertex.
Others:
  weapon          the weapon in hand's icon (forecolor = tint)
  ammo_num        the ammo count (guns only), a number by the weapon icon
  style           the saber style icon. style_fast / style_medium / style_strong / style_dual /
                  style_staff, if present, give that style's art (background) and tint.
  status          the Force effect icons (Protect toggle, Speed): square at the rect's height,
                  from the rect's right end leftwards when it's on the right half of the
                  screen, otherwise from the left end rightwards. Only as many as fit.
  power, power_off
                  the selected Force power icon, and its tint when short of Force (see CG_DrawGadgets)
  boss_name, boss_bar, boss_guard
                  the boss bar (see CG_DrawBossBarAt): name centred on boss_name, its colour
  vis_bar, vis_back, vis_notice, vis_hidden
                  the visibility meter (see CG_DrawLightMeter)
  heat_bar ...    placed now, drawn once guns have heat (Weapon Heat Stage 1)
Health pulses under 25%; Force flashes red when a power is short of it; ammo turns red when
empty and yellow on pickup, as before. (The parry cooldown bar is gone, 2026-12-07.)
===============================================================================
*/

#include "cg_headers.h"

#include "cg_media.h"
#include "../game/wp_saber.h"
#include "../game/g_difficulty.h"

extern void		CG_DrawStatusRow( const centity_t *cent, float x, float y, float h, float dir, int maxCount );
extern float	CG_DrawBossBarAt( const hudSlot_t *nameS, const hudSlot_t *barS, const hudSlot_t *guardS );

#define HUD_MAX_TICS	8

enum { HUD_LEFT, HUD_CENTER, HUD_RIGHT };

/*
-------------------------
Which menus are on
-------------------------
*/
qboolean CG_HudActive( void )
{
	static int		checked = -1;
	static qboolean	active = qfalse;
	if ( checked != cg.time )
	{//(asked many times a frame)
		checked = cg.time;
		active = (qboolean)( !cg_hudFiles.integer && cgi_UI_GetMenuByName( "hud" ) != NULL );
	}
	return active;
}

// the weapon menu for what's in hand: hud_saber, hud_gun, or none (fists, nothing)
static const char *Hud_StateMenu( void )
{
	if ( !cg.snap )
	{
		return NULL;
	}
	const int w = cg.snap->ps.weapon;
	if ( w == WP_SABER )
	{
		return "hud_saber";
	}
	if ( w == WP_NONE || w == WP_MELEE )
	{
		return NULL;
	}
	return "hud_gun";
}

static qboolean Hud_Item( const char *menu, const char *item, hudSlot_t *out )
{
	int x, y, w, h;
	out->found = (qboolean)( cgi_UI_GetMenuItemInfo( menu, item, &x, &y, &w, &h, out->color, &out->shader ) != 0 );
	if ( out->found )
	{
		out->w = (float)w;
		out->h = (float)h;
		out->x = x + w * 0.5f;
		out->y = y + h * 0.5f;
		out->font = cgi_UI_GetMenuItemFont( menu, item );
		out->special = cgi_UI_GetMenuItemSpecial( menu, item );
		out->align = cgi_UI_GetMenuItemAlign( menu, item );
	}
	return out->found;
}

int CG_HudSlot( const char *item, hudSlot_t *out )
{
	out->found = qfalse;
	if ( !CG_HudActive() )
	{
		return 0;
	}
	const char *state = Hud_StateMenu();
	if ( ( state && Hud_Item( state, item, out ) )
		|| Hud_Item( "hud", item, out )
		|| Hud_Item( "hud_boss", item, out )
		|| Hud_Item( "hud_stealth", item, out ) )
	{
		return 1;
	}
	//placed for the other weapon: not now
	hudSlot_t other;
	if ( ( ( !state || Q_stricmp( state, "hud_saber" ) ) && Hud_Item( "hud_saber", item, &other ) )
		|| ( ( !state || Q_stricmp( state, "hud_gun" ) ) && Hud_Item( "hud_gun", item, &other ) ) )
	{
		out->found = qfalse;
		return -1;
	}
	return 0;
}

/*
-------------------------
Built-in places, written like the menu: 2560x1440 with an anchor
-------------------------
*/
static void Hud_Default( hudSlot_t *out, float vx, float vy, float vw, float vh, int anchor, float r, float g, float b, float a )
{
	const float k = 480.0f / 1440.0f;
	const float xs = k * cgs.widthRatioCoef;
	out->found = qtrue;
	out->w = vw * xs;
	out->h = vh * k;
	switch ( anchor )
	{
	case HUD_RIGHT:		out->x = SCREEN_WIDTH - ( 2560.0f - vx ) * xs;		break;
	case HUD_CENTER:	out->x = SCREEN_WIDTH * 0.5f + ( vx - 1280.0f ) * xs;	break;
	default:			out->x = vx * xs;									break;
	}
	out->y = vy * k;
	out->x += out->w * 0.5f;//(stored by centre)
	out->y += out->h * 0.5f;
	VectorSet4( out->color, r, g, b, a );
	out->shader = 0;
	out->font = 0;
	out->special = 0;
	out->align = 1;//built-in numbers are centred
}

// a slot from the menu (1), the built-in one (0), or nothing (-1, placed for the other weapon)
static qboolean Hud_Get( const char *item, hudSlot_t *out, const hudSlot_t *def )
{
	const int r = CG_HudSlot( item, out );
	if ( r == 1 )
	{
		return qtrue;
	}
	if ( r == 0 && def )
	{
		*out = *def;
		return qtrue;
	}
	out->found = qfalse;
	return qfalse;
}

/*
-------------------------
Drawing pieces
-------------------------
*/
static void Hud_Color( vec4_t out, const float *a, const float *mod )
{
	for ( int i = 0; i < 4; i++ )
	{
		out[i] = a[i] * ( mod ? mod[i] : 1.0f );
	}
}

// the whole rect: its art, or a fill of its colour
static void Hud_Rect( const hudSlot_t *s, const float *mod )
{
	vec4_t c;
	Hud_Color( c, s->color, mod );
	const float x0 = s->x - s->w * 0.5f, y0 = s->y - s->h * 0.5f;
	if ( s->shader )
	{
		cgi_R_SetColor( c );
		CG_DrawPic( x0, y0, s->w, s->h, s->shader );
		cgi_R_SetColor( NULL );
	}
	else
	{
		CG_FillRect( x0, y0, s->w, s->h, c );
	}
}

// part of the rect: left to right if it's wide, bottom up if it's tall; art is cropped, not squashed
static void Hud_Fill( const hudSlot_t *s, float frac, const float *mod )
{
	frac = Com_Clamp( 0.0f, 1.0f, frac );
	if ( frac <= 0.0f )
	{
		return;
	}
	vec4_t c;
	Hud_Color( c, s->color, mod );
	const float x0 = s->x - s->w * 0.5f, y0 = s->y - s->h * 0.5f;
	const qboolean wide = (qboolean)( s->w / cgs.widthRatioCoef >= s->h );
	if ( s->shader )
	{
		cgi_R_SetColor( c );
		if ( wide )
		{
			CG_DrawPic2( x0, y0, s->w * frac, s->h, 0.0f, 0.0f, frac, 1.0f, s->shader );
		}
		else
		{
			CG_DrawPic2( x0, y0 + s->h * ( 1.0f - frac ), s->w, s->h * frac, 0.0f, 1.0f - frac, 1.0f, 1.0f, s->shader );
		}
		cgi_R_SetColor( NULL );
	}
	else if ( wide )
	{
		CG_FillRect( x0, y0, s->w * frac, s->h, c );
	}
	else
	{
		CG_FillRect( x0, y0 + s->h * ( 1.0f - frac ), s->w, s->h * frac, c );
	}
}

// the number's digits fill the box height (their own height, not the font's line height) and line
// up to the box edge its textalign names: left (0), centre (1) or right (2)
static void Hud_Number( const hudSlot_t *s, int value, const float *mod )
{
	vec4_t		c;
	const char	*text = va( "%d", value );
	const int	font = s->font ? s->font : cgs.media.qhFontSmall;
	const float	aspect = cgs.widthRatioCoef;
	Hud_Color( c, s->color, mod );
	const int	fh = cgi_R_Font_HeightPixels( font, 1.0f );
	float		scale = ( fh > 0 ) ? s->h / fh : 0.5f;
	float		b[4];
	for ( int pass = 0; pass < 2; pass++ )
	{//twice: a different size of the font can take over at the new scale
		cgi_R_Font_InkBounds( text, font, scale, aspect, b );
		const float inkH = b[3] - b[1];
		if ( inkH < 0.01f )
		{
			break;
		}
		scale *= s->h / inkH;
	}
	cgi_R_Font_InkBounds( text, font, scale, aspect, b );
	const float left = s->x - s->w * 0.5f;
	float x;
	switch ( s->align )
	{
	case 1:		x = s->x - ( b[0] + b[2] ) * 0.5f;	break;
	case 2:		x = left + s->w - b[2];				break;
	default:	x = left - b[0];					break;
	}
	cgi_R_Font_DrawStringF( x, s->y - s->h * 0.5f - b[1], text, c, font, -1, scale, aspect );
}

// <base>_tic1..8 (art only): tic1 fills first, a part-full tic fades
static void Hud_Tics( const char *base, float frac, const float *mod )
{
	hudSlot_t	tics[HUD_MAX_TICS];
	int			n = 0;
	for ( int i = 0; i < HUD_MAX_TICS; i++ )
	{
		if ( CG_HudSlot( va( "%s_tic%d", base, i + 1 ), &tics[n] ) != 1 )
		{
			break;
		}
		n++;
	}
	float left = Com_Clamp( 0.0f, 1.0f, frac ) * n;
	for ( int i = 0; i < n && left > 0.0f; i++ )
	{
		vec4_t m = { 1.0f, 1.0f, 1.0f, 1.0f };
		if ( mod )
		{
			VectorCopy4( mod, m );
		}
		if ( left < 1.0f )
		{
			m[3] *= left;
		}
		if ( tics[i].shader )
		{
			Hud_Rect( &tics[i], m );//whole, faded when part full (as stock)
		}
		left -= 1.0f;
	}
}

/*
-------------------------
Meter motion: easing, the loss trail, hit and gain moments
-------------------------
*/
// timings are cvars (cg_main.cpp) so they can be tuned in play; kept in sane ranges here
#define HUD_EASE_DOWN		Com_Clamp( 0.5f, 100.0f, cg_hudEaseDown.value )	// fill follows a drop (per second)
#define HUD_EASE_UP			Com_Clamp( 0.5f, 100.0f, cg_hudEaseUp.value )		// ...and a rise (slower, so refills read)
#define HUD_TRAIL_HOLD		Q_max( 0, cg_hudTrailHold.integer )					// ms the lost chunk waits
#define HUD_TRAIL_DRAIN		Com_Clamp( 0.05f, 20.0f, cg_hudTrailDrain.value )	// share of the bar drained per second
#define HUD_FLASH_MS		Q_max( 1, cg_hudFlashMs.integer )					// hit flash fade
#define HUD_EDGE_MS			Q_max( 1, cg_hudEdgeMs.integer )					// edge brightening after a change

typedef struct
{
	qboolean	init;
	int			lastTime;
	float		target;		// the real value last frame
	float		shown;		// the eased fill
	float		trail;		// the lingering loss
	int			trailHold;	// cg.time the trail starts draining
	int			hitTime;	// cg.time of the last drop
	int			gainTime;	// cg.time of the last rise
	int			dropTime;	// cg.time of the last drop of any size
} hudMeter_t;

static void Hud_MeterStep( hudMeter_t *m, float frac )
{
	frac = Com_Clamp( 0.0f, 1.0f, frac );
	const int dtMs = cg.time - m->lastTime;
	if ( !m->init || dtMs < 0 || dtMs > 1000 )
	{//first frame, a load, or a long pause: no motion
		m->init = qtrue;
		m->lastTime = cg.time;
		m->target = m->shown = m->trail = frac;
		m->hitTime = m->gainTime = m->dropTime = -100000;
		return;
	}
	m->lastTime = cg.time;
	const float dt = dtMs * 0.001f;

	if ( frac < m->target - 0.001f )
	{//dropped: the trail keeps the old fill. Only a new drop (none in the last 400 ms) or a real hit
	 //(5%+ at once) restarts the hold and the flash; the small ticks of a channeled power would
	 //otherwise keep the trail frozen until the power ends
		const qboolean fresh = (qboolean)( cg.time - m->dropTime > 400 || m->target - frac >= 0.05f );
		m->dropTime = cg.time;
		m->trail = Q_max( m->trail, m->shown );
		if ( fresh )
		{
			m->trailHold = cg.time + HUD_TRAIL_HOLD;
			m->hitTime = cg.time;
		}
	}
	else if ( frac > m->target + 0.001f )
	{
		m->gainTime = cg.time;
	}
	m->target = frac;

	const float rate = ( frac < m->shown ) ? HUD_EASE_DOWN : HUD_EASE_UP;
	m->shown += ( frac - m->shown ) * ( 1.0f - expf( -rate * dt ) );
	if ( fabsf( frac - m->shown ) < 0.002f )
	{
		m->shown = frac;
	}
	if ( cg.time >= m->trailHold )
	{
		m->trail -= HUD_TRAIL_DRAIN * dt;
	}
	m->trail = Q_max( m->trail, m->shown );
}

// a layer that needs art: drawn whole
static void Hud_Art( const char *item, const float *mod, float alpha )
{
	hudSlot_t s;
	if ( alpha > 0.0f && CG_HudSlot( item, &s ) == 1 && s.shader )
	{
		vec4_t m = { 1.0f, 1.0f, 1.0f, 1.0f };
		if ( mod )
		{
			VectorCopy4( mod, m );
		}
		m[3] *= alpha;
		Hud_Rect( &s, m );
	}
}

// a layer that needs art: cropped to frac
static void Hud_ArtFill( const char *item, float frac, const float *mod, float alpha )
{
	hudSlot_t s;
	if ( alpha > 0.0f && CG_HudSlot( item, &s ) == 1 && s.shader )
	{
		vec4_t m = { 1.0f, 1.0f, 1.0f, 1.0f };
		if ( mod )
		{
			VectorCopy4( mod, m );
		}
		m[3] *= alpha;
		Hud_Fill( &s, frac, m );
	}
}

/*
-------------------------
Rounded bars. The art is a pill: round ends, each end HUD_PILL_CAP of the image's width (a 2:1
image). The ends keep their shape at any length; only the middle stretches. A bar shorter than
its own height is drawn as the round shape, faded, instead of squashed.

Segmented bars: `special N` on <meter>_bar makes one pill per N points. Every pill has the art's
own shape (twice as long as the rect is tall) no matter how wide the rect is, so the bar's length
comes from the max value. A merged pill (shields: the part that refills by itself) is as long as
the pills it stands for, gaps included.
-------------------------
*/
#define HUD_PILL_CAP	0.25f
#define HUD_PILL_LEN	2.0f	// a pill's length, times its height (the art's shape)
#define HUD_MAX_SEGS	40
#define HUD_SEG_GAP		0.35f	// gap between pills, times the height

typedef struct
{
	int		count;						// 0: one bar, the rect's width
	float	unit;						// one pill, as a share of the max
	float	edge[HUD_MAX_SEGS + 1];		// pill i covers edge[i]..edge[i+1] of the value (0..1)
} hudSegs_t;

static void Hud_SegsFor( hudSegs_t *sg, int perPill, float maxValue, float refill )
{
	sg->count = 0;
	if ( perPill <= 0 || maxValue <= 0.0f )
	{
		return;
	}
	sg->unit = Com_Clamp( 0.001f, 1.0f, (float)perPill / maxValue );
	sg->edge[0] = 0.0f;
	float at = 0.0f;
	if ( refill > sg->unit * 1.01f && refill < 0.999f )
	{//the part that refills by itself: one long pill
		at = sg->edge[++sg->count] = refill;
	}
	if ( ( 1.0f - at ) / sg->unit > HUD_MAX_SEGS )
	{//too many pills (a huge max, e.g. from a script): one plain bar instead of a row off the screen
		sg->count = 0;
		return;
	}
	while ( at < 0.999f && sg->count < HUD_MAX_SEGS )
	{
		at = sg->edge[++sg->count] = Q_min( 1.0f, at + sg->unit );
	}
	sg->edge[sg->count] = 1.0f;
}

void CG_HudPill( qhandle_t shader, float x0, float y0, float w, float h, const vec4_t color )
{
	const float	cap = h * 0.5f * cgs.widthRatioCoef;	// on screen, an end is half the height wide
	vec4_t		c;
	VectorCopy4( color, c );
	if ( w <= 0.0f )
	{
		return;
	}
	if ( w < cap * 2.0f )
	{
		c[3] *= w / ( cap * 2.0f );
		w = cap * 2.0f;
	}
	cgi_R_SetColor( c );
	CG_DrawPic2( x0, y0, cap, h, 0.0f, 0.0f, HUD_PILL_CAP, 1.0f, shader );
	CG_DrawPic2( x0 + cap, y0, w - cap * 2.0f, h, HUD_PILL_CAP, 0.0f, 1.0f - HUD_PILL_CAP, 1.0f, shader );
	CG_DrawPic2( x0 + w - cap, y0, cap, h, 1.0f - HUD_PILL_CAP, 0.0f, 1.0f, 1.0f, shader );
	cgi_R_SetColor( NULL );
}

// one meter layer, filled to frac (whole: all of it). A wide rect is pills (sg: segmented, or
// NULL / count 0: one pill the rect's width); a tall rect keeps the plain crop (bottom up)
static void Hud_Layer( const char *item, const hudSegs_t *sg, float frac, qboolean whole, const float *mod, float alpha )
{
	hudSlot_t s;
	if ( alpha <= 0.0f || CG_HudSlot( item, &s ) != 1 || !s.shader )
	{
		return;
	}
	vec4_t m = { 1.0f, 1.0f, 1.0f, 1.0f };
	if ( mod )
	{
		VectorCopy4( mod, m );
	}
	m[3] *= alpha;
	if ( s.w / cgs.widthRatioCoef < s.h )
	{
		if ( whole )
		{
			Hud_Rect( &s, m );
		}
		else
		{
			Hud_Fill( &s, frac, m );
		}
		return;
	}
	vec4_t c;
	Hud_Color( c, s.color, m );
	const float x0 = s.x - s.w * 0.5f, y0 = s.y - s.h * 0.5f;
	frac = whole ? 1.0f : Com_Clamp( 0.0f, 1.0f, frac );
	if ( !sg || !sg->count )
	{
		CG_HudPill( s.shader, x0, y0, s.w * frac, s.h, c );
		return;
	}
	const float	len1 = s.h * HUD_PILL_LEN * cgs.widthRatioCoef;
	const float	gap = s.h * HUD_SEG_GAP * cgs.widthRatioCoef;
	float		x = x0;
	for ( int i = 0; i < sg->count; i++ )
	{
		const float span = sg->edge[i + 1] - sg->edge[i];
		const float n = span / sg->unit;				//how many pills this one stands for
		const float len = n * len1 + Q_max( 0.0f, n - 1.0f ) * gap;
		const float part = Com_Clamp( 0.0f, 1.0f, ( frac - sg->edge[i] ) / span );
		if ( part <= 0.0f )
		{
			break;
		}
		CG_HudPill( s.shader, x, y0, len * part, s.h, c );
		x += len + gap;
	}
}

// a meter's layers (see the top of the file). maxValue / refill: for segments (refill: the share
// that comes back by itself, one long pill; 0 = none). numDef: the number's built-in place (NULL = none)
static void Hud_Meter( const char *base, hudMeter_t *m, float frac, int value, float maxValue, float refill,
	const float *mod, const float *numMod, const hudSlot_t *numDef )
{
	Hud_MeterStep( m, frac );

	hudSlot_t	bar;
	hudSegs_t	sg;
	Hud_SegsFor( &sg, CG_HudSlot( va( "%s_bar", base ), &bar ) == 1 ? bar.special : 0, maxValue, refill );

	Hud_Layer( va( "%s_back", base ), &sg, 1.0f, qtrue, NULL, 1.0f );
	Hud_Tics( base, m->shown, mod );
	if ( m->trail > m->shown + 0.002f )
	{
		Hud_Layer( va( "%s_trail", base ), &sg, m->trail, qfalse, NULL, 1.0f );
	}
	Hud_Layer( va( "%s_bar", base ), &sg, m->shown, qfalse, mod, 1.0f );

	const int sinceHit = cg.time - m->hitTime;
	if ( sinceHit < HUD_FLASH_MS )
	{
		Hud_Layer( va( "%s_flash", base ), &sg, m->shown, qfalse, NULL, 1.0f - (float)sinceHit / HUD_FLASH_MS );
	}

	//the edge sprite rides the fill's end (on the bar's rect, or the back's)
	hudSlot_t edge, track;
	if ( m->shown > 0.0f && CG_HudSlot( va( "%s_edge", base ), &edge ) == 1 && edge.shader
		&& ( CG_HudSlot( va( "%s_bar", base ), &track ) == 1 || CG_HudSlot( va( "%s_back", base ), &track ) == 1 ) )
	{
		if ( track.w / cgs.widthRatioCoef >= track.h )
		{
			edge.x = track.x - track.w * 0.5f + track.w * m->shown;
			edge.y = track.y;
		}
		else
		{
			edge.x = track.x;
			edge.y = track.y + track.h * 0.5f - track.h * m->shown;
		}
		const int	since = Q_min( cg.time - m->gainTime, sinceHit );
		const float	boost = ( since < HUD_EDGE_MS ) ? 1.0f - (float)since / HUD_EDGE_MS : 0.0f;
		vec4_t		em = { 1.0f, 1.0f, 1.0f, 0.6f + 0.4f * boost };
		Hud_Rect( &edge, em );
	}

	Hud_Art( va( "%s_over", base ), NULL, 1.0f );

	hudSlot_t s;
	if ( Hud_Get( va( "%s_num", base ), &s, numDef ) )
	{
		Hud_Number( &s, value, numMod ? numMod : mod );
	}
}

/*
-------------------------
The elements
-------------------------
*/
static void Hud_Health( void )
{
	const playerState_t	*ps = &cg.snap->ps;
	const int			maxHealth = ps->stats[STAT_MAX_HEALTH] > 0 ? ps->stats[STAT_MAX_HEALTH] : 100;
	const float			frac = (float)ps->stats[STAT_HEALTH] / maxHealth;
	vec4_t				mod = { 1.0f, 1.0f, 1.0f, 1.0f };
	if ( frac < 0.25f )
	{//low: it pulses
		mod[3] = 0.55f + 0.45f * sin( cg.time * 0.01f );
	}
	static hudMeter_t	meter;
	Hud_Meter( "health", &meter, frac, ps->stats[STAT_HEALTH], (float)maxHealth, 0.0f, mod, NULL, NULL );
}

static void Hud_Shield( void )
{
	const playerState_t	*ps = &cg.snap->ps;
	const float			maxArmor = ps->stats[STAT_MAX_ARMOR] > 0 ? (float)ps->stats[STAT_MAX_ARMOR] : 200.0f;//(100 on Jedi Master)
	static hudMeter_t	meter;
	Hud_Meter( "shield", &meter, ps->stats[STAT_ARMOR] / maxArmor, ps->stats[STAT_ARMOR], maxArmor, G_ShieldRegenCap() / maxArmor, NULL, NULL, NULL );
}

static void Hud_Force( const centity_t *cent )
{
	if ( !cent->gent || !cent->gent->client || !cent->gent->client->ps.forcePowersKnown )
	{
		return;
	}
	const playerState_t *ps = &cent->gent->client->ps;

	//flash red (with the stock "no Force" sound) while forceHUDTotalFlashTime runs
	qboolean flash = qfalse;
	if ( cg.forceHUDTotalFlashTime > cg.time )
	{
		flash = qtrue;
		if ( cg.forceHUDNextFlashTime < cg.time )
		{
			cg.forceHUDNextFlashTime = cg.time + 400;
			cgi_S_StartSound( NULL, 0, CHAN_AUTO, cgs.media.noforceSound );
			cg.forceHUDActive = (qboolean)!cg.forceHUDActive;
		}
	}
	else
	{
		cg.forceHUDNextFlashTime = 0;
		cg.forceHUDActive = qtrue;
	}

	const float	maxForce = ps->forcePowerMax > 0 ? (float)ps->forcePowerMax : 100.0f;
	vec4_t		mod = { 1.0f, 1.0f, 1.0f, 1.0f };
	if ( flash )
	{
		VectorSet4( mod, 1.0f, 0.25f, 0.2f, 1.0f );
	}
	else if ( ps->forcePower > maxForce )
	{//supercharged: it glows
		const float p = 0.85f + 0.15f * sin( cg.time * 0.005f );
		VectorSet4( mod, 1.0f / p, 1.0f / p, 1.0f / p, 1.0f );
	}
	static hudMeter_t	meter;
	Hud_Meter( "force", &meter, ps->forcePower / maxForce, ps->forcePower, maxForce, 0.0f, mod, NULL, NULL );
}

static void Hud_Ammo( void )
{
	const playerState_t	*ps = &cg.snap->ps;
	const int			w = ps->weapon;
	if ( w <= WP_NONE || w >= WP_NUM_WEAPONS || w == WP_SABER || w == WP_STUN_BATON || w == WP_MELEE )
	{
		return;
	}
	const int ammoIndex = weaponData[w].ammoIndex;
	if ( ammoIndex <= AMMO_NONE || ammoIndex >= AMMO_MAX )
	{
		return;
	}
	const int cur = ps->ammo[ammoIndex];
	if ( cur < 0 )
	{
		return;
	}
	if ( cg.oldammo < cur )
	{//just picked some up
		cg.oldAmmoTime = cg.time + 200;
	}
	cg.oldammo = cur;

	vec4_t numMod = { 1.0f, 1.0f, 1.0f, 1.0f };
	if ( cur <= 0 )
	{
		VectorSet4( numMod, 1.0f, 0.2f, 0.2f, 1.0f );
	}
	else if ( cg.predicted_player_state.weaponstate == WEAPON_FIRING && cg.predicted_player_state.weaponTime > 100 )
	{
		VectorSet4( numMod, 0.7f, 0.7f, 0.7f, 1.0f );
	}
	else if ( cg.oldAmmoTime > cg.time )
	{
		VectorSet4( numMod, 1.0f, 1.0f, 0.3f, 1.0f );
	}
	//just the number, by the weapon icon (only if ammo_num is placed)
	hudSlot_t s;
	if ( Hud_Get( "ammo_num", &s, NULL ) )
	{
		Hud_Number( &s, cur, numMod );
	}
}

// Weapon Heat Stage 1 fills this in; until then the heat placeholders stay empty
static float Hud_HeatFrac( void )
{
	return -1.0f;
}

static void Hud_Heat( void )
{
	const float heat = Hud_HeatFrac();
	if ( heat < 0.0f )
	{
		return;
	}
	static hudMeter_t meter;
	Hud_Meter( "heat", &meter, heat, (int)( heat * 100.0f ), 100.0f, 0.0f, NULL, NULL, NULL );
}

static void Hud_Weapon( void )
{
	const int w = cg.snap->ps.weapon;
	if ( w <= WP_NONE || w >= WP_NUM_WEAPONS )
	{
		return;
	}
	CG_RegisterWeapon( w );
	if ( !cg_weapons[w].weaponIcon )
	{
		return;
	}
	hudSlot_t s, def;
	Hud_Default( &def, 2370, 1236, 96, 96, HUD_RIGHT, 1.0f, 1.0f, 1.0f, 0.9f );
	if ( !Hud_Get( "weapon", &s, &def ) )
	{
		return;
	}
	cgi_R_SetColor( s.color );
	CG_DrawPic( s.x - s.w * 0.5f, s.y - s.h * 0.5f, s.w, s.h, cg_weapons[w].weaponIcon );
	cgi_R_SetColor( NULL );
}

static void Hud_Style( const centity_t *cent )
{
	if ( cg.snap->ps.weapon != WP_SABER || !cent->gent || !cent->gent->client )
	{
		return;
	}
	static qhandle_t	art[3];
	if ( !art[0] )
	{
		art[0] = cgi_R_RegisterShaderNoMip( "gfx/hud/saber_fast" );
		art[1] = cgi_R_RegisterShaderNoMip( "gfx/hud/saber_med" );
		art[2] = cgi_R_RegisterShaderNoMip( "gfx/hud/saber_strong" );
	}
	if ( !cg.saberAnimLevelPending )
	{//uninitialized after a loadgame
		cg.saberAnimLevelPending = cent->gent->client->ps.saberAnimLevel;
	}
	const char	*own;
	int			stock;
	vec4_t		tint = { 1.0f, 1.0f, 1.0f, 1.0f };
	switch ( cg.saberAnimLevelPending )
	{
	case SS_FAST:
	case SS_TAVION:		own = "style_fast";		stock = 0;	break;
	case SS_DUAL:		own = "style_dual";		stock = 1;	break;
	case SS_STAFF:		own = "style_staff";	stock = 1;	break;
	case SS_MEDIUM:		own = "style_medium";	stock = 1;	break;
	case SS_KATARN:		own = "style_medium";	stock = 1;	VectorSet4( tint, 0.4f, 1.0f, 0.4f, 1.0f );	break;
	default:			own = "style_strong";	stock = 2;	break;
	}
	hudSlot_t s, def, art2;
	Hud_Default( &def, 2140, 1236, 96, 96, HUD_RIGHT, 1.0f, 1.0f, 1.0f, 1.0f );
	if ( !Hud_Get( "style", &s, &def ) )
	{
		return;
	}
	qhandle_t shader = art[stock];
	if ( CG_HudSlot( own, &art2 ) == 1 )
	{//the menu's own art and tint for this style
		if ( art2.shader )
		{
			shader = art2.shader;
		}
		VectorCopy4( art2.color, s.color );
	}
	vec4_t c;
	Hud_Color( c, s.color, tint );
	cgi_R_SetColor( c );
	CG_DrawPic( s.x - s.w * 0.5f, s.y - s.h * 0.5f, s.w, s.h, shader );
	cgi_R_SetColor( NULL );
}

static void Hud_Status( const centity_t *cent )
{
	hudSlot_t s, def;
	Hud_Default( &def, 70, 1190, 420, 44, HUD_LEFT, 1.0f, 1.0f, 1.0f, 1.0f );
	if ( !Hud_Get( "status", &s, &def ) )
	{
		return;
	}
	const float iconW = s.h * cgs.widthRatioCoef;
	const float step = iconW + 2.0f * cgs.widthRatioCoef;
	const int	fit = Q_max( 1, (int)( ( s.w + 2.0f * cgs.widthRatioCoef ) / step ) );
	if ( s.x > SCREEN_WIDTH * 0.5f )
	{
		CG_DrawStatusRow( cent, s.x + s.w * 0.5f - iconW, s.y - s.h * 0.5f, s.h, -1.0f, fit );
	}
	else
	{
		CG_DrawStatusRow( cent, s.x - s.w * 0.5f, s.y - s.h * 0.5f, s.h, 1.0f, fit );
	}
}

static void Hud_Boss( void )
{
	static float	lastAlpha = 0.0f;
	hudSlot_t		name, bar, guard;
	const int		rn = CG_HudSlot( "boss_name", &name );
	const int		rb = CG_HudSlot( "boss_bar", &bar );
	const int		rg = CG_HudSlot( "boss_guard", &guard );
	if ( lastAlpha > 0.0f )
	{
		void *menu = cgi_UI_GetMenuByName( "hud_boss" );
		if ( menu )
		{
			cgi_UI_Menu_Paint( menu, qtrue );
		}
	}
	lastAlpha = CG_DrawBossBarAt( rn == 1 ? &name : NULL, rb == 1 ? &bar : NULL, rg == 1 ? &guard : NULL );
}

/*
-------------------------
CG_DrawNewHud
-------------------------
*/
void CG_DrawNewHud( centity_t *cent )
{
	if ( !cg.snap || !cent )
	{
		return;
	}
	//the art first, the values over it
	cgi_UI_Menu_Paint( cgi_UI_GetMenuByName( "hud" ), qtrue );
	const char *state = Hud_StateMenu();
	if ( state )
	{
		void *menu = cgi_UI_GetMenuByName( state );
		if ( menu )
		{
			cgi_UI_Menu_Paint( menu, qtrue );
		}
	}

	Hud_Boss();
	Hud_Health();
	Hud_Shield();
	Hud_Force( cent );
	Hud_Weapon();
	Hud_Ammo();
	Hud_Heat();
	Hud_Style( cent );
	Hud_Status( cent );
	cgi_R_SetColor( NULL );
}
