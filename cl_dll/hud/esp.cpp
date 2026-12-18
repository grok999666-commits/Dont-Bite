#include "hud.h"
#include "cl_util.h"
#include "parsemsg.h"
#include "triangleapi.h"
#include "event_api.h"
#include "in_buttons.h"
#include "usercmd.h"
#include "pmtrace.h"
#include "screenfade.h"
#include "com_model.h"
#include "studio.h"
#include "mobility_int.h"
#include <stdio.h>
#include <string.h>
#include <math.h>

#define PI_F 3.14159265f

// Заполняется из view.cpp (V_CalcNormalRefdef): g_EspPunch = pparams->punchangle
float g_EspPunch[3] = { 0.0f, 0.0f, 0.0f };

// silent aim: DoAim кладёт сюда углы цели, ESP_CreateMove подставляет их только в команду
static float g_SilentYaw = 0.0f, g_SilentPitch = 0.0f, g_SilentTime = -100.0f;

// ---------------------------------------------------------------- кости и хитбоксы
// Заполняется из GameStudioModelRenderer.cpp (после StudioSetupBones) для каждого отрисованного игрока.

#define ESP_MAXBONES 128
#define ESP_MAXHB 32

struct espbones_t
{
	float time;
	int numBones;
	short parent[ESP_MAXBONES];
	Vector bone[ESP_MAXBONES];
	int numHb;
	int hbGroup[ESP_MAXHB];
	Vector hb[ESP_MAXHB];
	Vector hbc[ESP_MAXHB][8]; // углы хитбоксов (для рисования)
};

static espbones_t g_Bones[MAX_PLAYERS + 1];

// какой хитбокс выбран для наводки (для синей подсветки и отдельной кости тихого аима)
static int g_ModeOverride = -1; // >= 0: кость вместо ch_aim_bone (для silent)
static int g_PickHb = -1;       // индекс хитбокса, выбранного последним вызовом ChooseAimPoint
static int g_AimPlayer = 0;
static int g_AimHb = -1;
static float g_AimTime = -100.0f;

void ESP_StoreBones(int idx, studiohdr_t *hdr, float (*bt)[3][4])
{
	if (idx < 1 || idx > MAX_PLAYERS || !hdr || !bt)
		return;

	espbones_t &b = g_Bones[idx];

	int nb = hdr->numbones;
	if (nb > ESP_MAXBONES)
		nb = ESP_MAXBONES;
	mstudiobone_t *pb = (mstudiobone_t *)((byte *)hdr + hdr->boneindex);
	for (int i = 0; i < nb; i++)
	{
		b.bone[i] = Vector(bt[i][0][3], bt[i][1][3], bt[i][2][3]);
		b.parent[i] = (short)pb[i].parent;
	}
	b.numBones = nb;

	int nh = hdr->numhitboxes;
	if (nh > ESP_MAXHB)
		nh = ESP_MAXHB;
	mstudiobbox_t *ph = (mstudiobbox_t *)((byte *)hdr + hdr->hitboxindex);
	int cnt = 0;
	for (int j = 0; j < nh; j++)
	{
		int bn = ph[j].bone;
		if (bn < 0 || bn >= nb)
			continue;
		float mx = (ph[j].bbmin[0] + ph[j].bbmax[0]) * 0.5f;
		float my = (ph[j].bbmin[1] + ph[j].bbmax[1]) * 0.5f;
		float mz = (ph[j].bbmin[2] + ph[j].bbmax[2]) * 0.5f;
		b.hb[cnt] = Vector(
			mx * bt[bn][0][0] + my * bt[bn][0][1] + mz * bt[bn][0][2] + bt[bn][0][3],
			mx * bt[bn][1][0] + my * bt[bn][1][1] + mz * bt[bn][1][2] + bt[bn][1][3],
			mx * bt[bn][2][0] + my * bt[bn][2][1] + mz * bt[bn][2][2] + bt[bn][2][3]);
		b.hbGroup[cnt] = ph[j].group;
		for (int k = 0; k < 8; k++)
		{
			float cx = (k & 1) ? ph[j].bbmax[0] : ph[j].bbmin[0];
			float cy = (k & 2) ? ph[j].bbmax[1] : ph[j].bbmin[1];
			float cz = (k & 4) ? ph[j].bbmax[2] : ph[j].bbmin[2];
			b.hbc[cnt][k] = Vector(
				cx * bt[bn][0][0] + cy * bt[bn][0][1] + cz * bt[bn][0][2] + bt[bn][0][3],
				cx * bt[bn][1][0] + cy * bt[bn][1][1] + cz * bt[bn][1][2] + bt[bn][1][3],
				cx * bt[bn][2][0] + cy * bt[bn][2][1] + cz * bt[bn][2][2] + bt[bn][2][3]);
		}
		cnt++;
	}
	b.numHb = cnt;
	b.time = gEngfuncs.GetClientTime();
}

static bool HasBones(int i)
{
	if (i < 1 || i > MAX_PLAYERS)
		return false;
	return g_Bones[i].numHb > 0 && (gEngfuncs.GetClientTime() - g_Bones[i].time) < 0.15f;
}

// группы хитбоксов CS: 1 голова, 2 грудь, 3 живот, 4/5 руки, 6/7 ноги
static bool HbGroupPoint(int i, int group, Vector &out)
{
	espbones_t &b = g_Bones[i];
	for (int j = 0; j < b.numHb; j++)
	{
		if (b.hbGroup[j] == group)
		{
			out = b.hb[j];
			return true;
		}
	}
	return false;
}

static int HbGroupIndex(int i, int group)
{
	espbones_t &b = g_Bones[i];
	for (int k = 0; k < b.numHb; k++)
		if (b.hbGroup[k] == group)
			return k;
	return -1;
}

// ---------------------------------------------------------------- состояние новых функций

static void Cmd_Menu();
static void Cmd_QuickSwitch();
static void Cmd_LuSave();
static void Cmd_LuClear();
static void Cmd_ProfSave();
static void Cmd_ProfLoad();
static void Cmd_Bot();
static void Cmd_MUp();
static void Cmd_MDown();
static void Cmd_MLeft();
static void Cmd_MRight();
static void Cmd_MOk();
static void Cmd_MPrev();
static void Cmd_MNext();
static void Cmd_Toggle();
static void Cmd_LegitPreset();
static void Cmd_Buy();
static void Cmd_AimKeyDown();
static void Cmd_AimKeyUp();
static void AddTouchButtons();
static void UpdateTouchButtons();
void ESP_MenuKey(int key);

extern void ESP_SetThirdPerson(int on);
static bool g_ThirdOn = false;

static float Cv(const char *name);
static bool g_AimKeyDown = false;
static float g_HitTime = -100.0f;     // оценочное попадание (по лучу выстрела и хитбоксам)
static float g_BuyAt = -1.0f;         // когда выполнить автозакупку
static int g_LineW = 2;               // толщина линий DrawLine

static bool g_MenuOpen = false;
static int g_MenuPage = 0;
static int g_MenuSel = 0;
static float g_MenuAng[3] = { 0.0f, 0.0f, 0.0f };

static float g_KillTime = -100.0f;
static bool g_KillHS = false;

static bool g_QsPending = false;
static float g_QsTime = 0.0f;

static Vector g_Vel; // скорость игрока (по смещению origin)

struct tracer_t
{
	Vector a, b;
	float t;
};
static tracer_t g_Tracers[16];
static int g_TracerPos = 0;

static const char *g_HitSnd[5] = { "", "player/bhit_flesh-1.wav", "buttons/blip1.wav", "buttons/bell1.wav", "weapons/c4_beep1.wav" };
static const char *g_KillSnd[5] = { "", "player/headshot1.wav", "buttons/bell1.wav", "buttons/button9.wav", "weapons/c4_beep2.wav" };

static void PlayCh(const char *fileCvar, const char *volCvar_unused, int sel, const char **table)
{
	(void)volCvar_unused;
	const char *custom = gEngfuncs.pfnGetCvarString(fileCvar);
	const char *name = NULL;
	if (custom && custom[0])
		name = custom;
	else if (sel >= 1 && sel <= 4)
		name = table[sel];
	if (!name)
		return;
	float vol = Cv("ch_snd_vol");
	if (vol < 0.0f) vol = 0.0f;
	if (vol > 1.0f) vol = 1.0f;
	gEngfuncs.pfnPlaySoundByName((char *)name, vol);
}

// вызывается из death.cpp
void ESP_OnKill(int killer, int victim, int headshot)
{
	cl_entity_t *local = gEngfuncs.GetLocalPlayer();
	if (local && killer == local->index && victim != killer)
	{
		g_KillTime = gEngfuncs.GetClientTime();
		g_KillHS = headshot != 0;
		if (gEngfuncs.pfnGetCvarFloat("sv_cheats") != 0.0f && gEngfuncs.pfnGetCvarFloat("ch_killsound") != 0.0f)
			PlayCh("ch_killsound_file", "", (int)gEngfuncs.pfnGetCvarFloat("ch_killsound"), g_KillSnd);
	}
}

// вызывается из timer.cpp в начале раунда (сообщение RoundTime)
void ESP_OnRoundStart()
{
	g_BuyAt = gEngfuncs.GetClientTime() + 0.7f;
}

// вызывается из HUD_Key_Event (input.cpp). Возврат 0 = клавишу съедает меню.
int ESP_KeyEvent(int down, int key, const char *binding)
{
	// ch_keys 1: печатает код и привязку нажатой клавиши в консоль (для отладки)
	if (down && gEngfuncs.pfnGetCvarFloat("ch_keys") != 0.0f)
		gEngfuncs.Con_Printf("ch: key %d binding '%s'\n", key, binding ? binding : "");

	if (!g_MenuOpen)
		return 1;

	// Управление по ПРИВЯЗКЕ клавиши, а не по коду: работает на любой версии движка.
	// Стрелки и WASD (+forward/+back/+moveleft/+moveright), пробел (+jump) и Enter = выбрать, Esc = закрыть.
	int act = 0; // 128 вверх, 129 вниз, 130 влево, 131 вправо, 13 выбор, 27 закрыть
	if (binding && binding[0])
	{
		if (!strcmp(binding, "+forward")) act = 128;
		else if (!strcmp(binding, "+back")) act = 129;
		else if (!strcmp(binding, "+moveleft") || !strcmp(binding, "+left")) act = 130;
		else if (!strcmp(binding, "+moveright") || !strcmp(binding, "+right")) act = 131;
		else if (!strcmp(binding, "+jump")) act = 13;
	}
	if (!act)
	{
		if (key == 128 || key == 129 || key == 130 || key == 131 || key == 13 || key == 27)
			act = key;
		else if (key == 113) // Q
			act = 140;
		else if (key == 101) // E
			act = 141;
	}
	if (!act)
		return 1;

	if (down)
		ESP_MenuKey(act);
	return 0;
}

// ---------------------------------------------------------------- init

int CHudESP::Init()
{
	m_iFlags = HUD_ACTIVE;
	m_pCvar = CVAR_CREATE("ch_wh", "0", FCVAR_ARCHIVE);
	m_pAim = CVAR_CREATE("ch_aim", "0", FCVAR_ARCHIVE);
	m_pAimFov = CVAR_CREATE("ch_aim_fov", "30", FCVAR_ARCHIVE);
	m_pAimSmooth = CVAR_CREATE("ch_aim_smooth", "5", FCVAR_ARCHIVE);
	// 0 = голова, 1 = шея, 2 = грудь, 3 = живот, 4 = ближайший к прицелу хитбокс (все кости), 5 = своя высота (ch_aim_z)
	CVAR_CREATE("ch_aim_bone", "4", FCVAR_ARCHIVE);
	CVAR_CREATE("ch_aim_z", "14", FCVAR_ARCHIVE);
	CVAR_CREATE("ch_aim_always", "0", FCVAR_ARCHIVE);  // 1 = наводиться всегда, 0 = только при стрельбе
	CVAR_CREATE("ch_aim_vis", "1", FCVAR_ARCHIVE);     // 1 = не наводиться сквозь стены
	CVAR_CREATE("ch_aim_prio", "0", FCVAR_ARCHIVE);    // 0 = ближайший к прицелу, 1 = ближайший по расстоянию
	CVAR_CREATE("ch_aim_circle", "0", FCVAR_ARCHIVE);  // 1 = рисовать круг FOV аима
	CVAR_CREATE("ch_silent_bone", "-1", FCVAR_ARCHIVE);  // кость для тихого аима (-1 = как ch_aim_bone)
	CVAR_CREATE("ch_wh_hbox", "0", FCVAR_ARCHIVE);       // рисовать хитбоксы врагов
	CVAR_CREATE("ch_aim_hbox", "1", FCVAR_ARCHIVE);      // синяя подсветка хитбокса, в который целится аим
	CVAR_CREATE("ch_aim_hold", "0", FCVAR_ARCHIVE);      // 1 = аим только пока зажата кнопка (+ch_aimkey)
	CVAR_CREATE("ch_aim_react", "0", FCVAR_ARCHIVE);     // реакция: задержка перед наводкой, мс
	CVAR_CREATE("ch_tracer_w", "2", FCVAR_ARCHIVE);      // толщина трассеров
	CVAR_CREATE("ch_tracer_t", "0.6", FCVAR_ARCHIVE);    // время жизни трассеров, сек
	CVAR_CREATE("ch_tracer_col", "255 200 0", FCVAR_ARCHIVE);
	CVAR_CREATE("ch_hitsound", "0", FCVAR_ARCHIVE);      // 0 выкл, 1-4 звук (оценочное попадание)
	CVAR_CREATE("ch_killsound", "0", FCVAR_ARCHIVE);     // 0 выкл, 1-4 звук убийства
	CVAR_CREATE("ch_hitsound_file", "", FCVAR_ARCHIVE);  // свой файл, путь внутри папки sound (например ch/hit.wav)
	CVAR_CREATE("ch_killsound_file", "", FCVAR_ARCHIVE);
	CVAR_CREATE("ch_snd_vol", "0.8", FCVAR_ARCHIVE);
	CVAR_CREATE("ch_duckhop", "0", FCVAR_ARCHIVE);       // бхоп + присед в воздухе
	CVAR_CREATE("ch_spin", "0", FCVAR_ARCHIVE);          // вращение персонажа (видно от 3 лица)
	CVAR_CREATE("ch_spin_speed", "720", FCVAR_ARCHIVE);  // град/сек
	CVAR_CREATE("ch_spin_dir", "1", FCVAR_ARCHIVE);      // 1 или -1
	CVAR_CREATE("ch_antismoke", "0", FCVAR_ARCHIVE);     // 0 выкл, 1 прозрачный дым, 2 без дыма
	CVAR_CREATE("ch_antismoke_alpha", "40", FCVAR_ARCHIVE);
	CVAR_CREATE("ch_autobuy", "0", FCVAR_ARCHIVE);       // закупка в начале раунда
	CVAR_CREATE("ch_autobuy_set", "1", FCVAR_ARCHIVE);
	CVAR_CREATE("ch_buy1", "ak47,vesthelm,flash,sgren", FCVAR_ARCHIVE);
	CVAR_CREATE("ch_buy2", "m4a1,vesthelm,hegren,flash", FCVAR_ARCHIVE);
	CVAR_CREATE("ch_buy3", "deagle,vest", FCVAR_ARCHIVE);
	CVAR_CREATE("ch_touch", "1", FCVAR_ARCHIVE);         // экранные кнопки меню (Android)
	CVAR_CREATE("ch_touch_size", "1", FCVAR_ARCHIVE);
	CVAR_CREATE("ch_touch_alpha", "150", FCVAR_ARCHIVE);
	CVAR_CREATE("ch_theme", "0", FCVAR_ARCHIVE);
	CVAR_CREATE("ch_menustyle", "0", FCVAR_ARCHIVE);
	CVAR_CREATE("ch_opt_dist", "0", FCVAR_ARCHIVE);
	CVAR_CREATE("ch_opt_skel", "0", FCVAR_ARCHIVE);
	CVAR_CREATE("ch_third", "0", FCVAR_ARCHIVE);         // вид от третьего лица
	CVAR_CREATE("ch_third_dist", "100", FCVAR_ARCHIVE);  // расстояние камеры
	CVAR_CREATE("ch_third_yaw", "0", FCVAR_ARCHIVE);     // 0 = камера сзади
	CVAR_CREATE("ch_aim_silent", "0", FCVAR_ARCHIVE);  // 1 = тихий аим: пули летят в цель, камера не двигается
	CVAR_CREATE("ch_wh_team", "1", FCVAR_ARCHIVE);     // 1 = показывать своих
	CVAR_CREATE("ch_wh_lines", "0", FCVAR_ARCHIVE);    // линии к врагам
	CVAR_CREATE("ch_wh_all", "0", FCVAR_ARCHIVE);      // показывать и тех, кого клиент давно не обновлял
	CVAR_CREATE("ch_wh_hp", "0", FCVAR_ARCHIVE);       // полоска здоровья (3)
	CVAR_CREATE("ch_wh_skel", "0", FCVAR_ARCHIVE);     // скелет по костям (5)
	CVAR_CREATE("ch_wh_items", "0", FCVAR_ARCHIVE);    // ESP на оружие и бомбу на земле (7)
	CVAR_CREATE("ch_wh_items_range", "1500", FCVAR_ARCHIVE);
	CVAR_CREATE("ch_bomb_timer", "0", FCVAR_ARCHIVE);  // таймер бомбы (8)
	CVAR_CREATE("ch_plist", "0", FCVAR_ARCHIVE);       // список игроков сбоку (11)
	CVAR_CREATE("ch_col_vis", "255 255 0", FCVAR_ARCHIVE);  // цвет видимого врага "R G B" (6)
	CVAR_CREATE("ch_col_hid", "255 50 50", FCVAR_ARCHIVE);  // цвет врага за стеной
	CVAR_CREATE("ch_col_team", "0 255 50", FCVAR_ARCHIVE);  // цвет своих
	CVAR_CREATE("ch_radar", "0", FCVAR_ARCHIVE);
	CVAR_CREATE("ch_radar_size", "160", FCVAR_ARCHIVE);
	CVAR_CREATE("ch_radar_range", "1500", FCVAR_ARCHIVE);
	CVAR_CREATE("ch_trigger", "0", FCVAR_ARCHIVE);     // триггербот
	CVAR_CREATE("ch_trigger_fov", "2", FCVAR_ARCHIVE);
	CVAR_CREATE("ch_autoscope", "0", FCVAR_ARCHIVE);   // снайперки: сам зумит, когда враг на прицеле (28)
	CVAR_CREATE("ch_bhop", "0", FCVAR_ARCHIVE);        // автобхоп
	CVAR_CREATE("ch_autostrafe", "0", FCVAR_ARCHIVE);  // автострейф в воздухе по движению мыши (32)
	CVAR_CREATE("ch_autoduck", "0", FCVAR_ARCHIVE);    // присед в воздухе, отпускается перед приземлением (33)
	CVAR_CREATE("ch_autoduck_h", "24", FCVAR_ARCHIVE);
	CVAR_CREATE("ch_autostop", "0", FCVAR_ARCHIVE);    // останавливаться при стрельбе (точнее стрельба)
	CVAR_CREATE("ch_stamina", "0", FCVAR_ARCHIVE);     // sv_enablebunnyhopping 1 на сервере (35)
	CVAR_CREATE("ch_fov", "0", FCVAR_ARCHIVE);         // свой FOV (13), 0 = не трогать
	CVAR_CREATE("ch_rcs", "0", FCVAR_ARCHIVE);         // компенсация отдачи
	CVAR_CREATE("ch_rcs_scale", "2", FCVAR_ARCHIVE);
	// сила отдачи по классам оружия (-1 = брать ch_rcs_scale) (61)
	CVAR_CREATE("ch_rcs_rifle", "-1", FCVAR_ARCHIVE);
	CVAR_CREATE("ch_rcs_smg", "-1", FCVAR_ARCHIVE);
	CVAR_CREATE("ch_rcs_pistol", "-1", FCVAR_ARCHIVE);
	CVAR_CREATE("ch_rcs_sniper", "-1", FCVAR_ARCHIVE);
	CVAR_CREATE("ch_rcs_shotgun", "-1", FCVAR_ARCHIVE);
	CVAR_CREATE("ch_rcs_mg", "-1", FCVAR_ARCHIVE);
	CVAR_CREATE("ch_aim_maxspeed", "0", FCVAR_ARCHIVE);   // предел скорости аима, град/сек, 0 = без предела (62)
	CVAR_CREATE("ch_aim_jitter", "0", FCVAR_ARCHIVE);     // случайный сдвиг прицела, градусы (64)
	CVAR_CREATE("ch_aim_head_chance", "50", FCVAR_ARCHIVE); // для ch_aim_bone 6: шанс головы в %
	CVAR_CREATE("ch_aim_rand_time", "0.7", FCVAR_ARCHIVE);  // как часто перебрасывать кость (сек)
	CVAR_CREATE("ch_trigger_delay", "0", FCVAR_ARCHIVE);  // задержка триггера, мс (63)
	CVAR_CREATE("ch_tracers", "0", FCVAR_ARCHIVE);        // трассеры своих пуль (46)
	CVAR_CREATE("ch_hitmarker", "0", FCVAR_ARCHIVE);      // маркер при убийстве (47)
	CVAR_CREATE("ch_fps", "0", FCVAR_ARCHIVE);            // FPS и пинг (49)
	CVAR_CREATE("ch_speed", "0", FCVAR_ARCHIVE);          // скорость (50)
	CVAR_CREATE("ch_gren_path", "0", FCVAR_ARCHIVE);      // траектория гранаты (51)
	CVAR_CREATE("ch_gren_grav", "0.55", FCVAR_ARCHIVE);   // множитель гравитации гранаты
	CVAR_CREATE("ch_lu", "0", FCVAR_ARCHIVE);             // точки для бросков (56)
	CVAR_CREATE("ch_lu_auto", "0", FCVAR_ARCHIVE);        // автоброс на точке
	CVAR_CREATE("ch_qs_delay", "0.12", FCVAR_ARCHIVE);    // быстрая смена оружия (60)
	CVAR_CREATE("ch_ducktap", "0", FCVAR_ARCHIVE);        // приседание в кадр приземления (68)
	for (int n = 1; n <= 8; n++)
	{
		char nm[16];
		snprintf(nm, sizeof(nm), "ch_lu%d", n);
		CVAR_CREATE(nm, "", FCVAR_ARCHIVE);
	}
	for (int n = 1; n <= 5; n++)
	{
		char nm[16];
		snprintf(nm, sizeof(nm), "ch_prof%d", n);
		CVAR_CREATE(nm, "", FCVAR_ARCHIVE);
	}
	gEngfuncs.pfnAddCommand("ch_menu", Cmd_Menu);
	gEngfuncs.pfnAddCommand("ch_qs", Cmd_QuickSwitch);
	gEngfuncs.pfnAddCommand("ch_lu_save", Cmd_LuSave);
	gEngfuncs.pfnAddCommand("ch_lu_clear", Cmd_LuClear);
	gEngfuncs.pfnAddCommand("ch_profile_save", Cmd_ProfSave);
	gEngfuncs.pfnAddCommand("ch_profile_load", Cmd_ProfLoad);
	gEngfuncs.pfnAddCommand("ch_bot", Cmd_Bot);
	// управление меню командами: можно повесить на любые клавиши (bind w ch_m_up и т.д.)
	gEngfuncs.pfnAddCommand("ch_m_up", Cmd_MUp);
	gEngfuncs.pfnAddCommand("ch_m_down", Cmd_MDown);
	gEngfuncs.pfnAddCommand("ch_m_left", Cmd_MLeft);
	gEngfuncs.pfnAddCommand("ch_m_right", Cmd_MRight);
	gEngfuncs.pfnAddCommand("ch_m_ok", Cmd_MOk);
	gEngfuncs.pfnAddCommand("ch_m_prev", Cmd_MPrev);
	gEngfuncs.pfnAddCommand("ch_m_next", Cmd_MNext);
	gEngfuncs.pfnAddCommand("ch_toggle", Cmd_Toggle);
	gEngfuncs.pfnAddCommand("ch_legit_preset", Cmd_LegitPreset);
	gEngfuncs.pfnAddCommand("ch_buy", Cmd_Buy);
	gEngfuncs.pfnAddCommand("+ch_aimkey", Cmd_AimKeyDown);
	gEngfuncs.pfnAddCommand("-ch_aimkey", Cmd_AimKeyUp);
	CVAR_CREATE("ch_keys", "0", 0);
	// клавиша меню: Insert всегда; правый Shift только если эта версия движка различает левый/правый
	gEngfuncs.pfnClientCmd("bind ins ch_menu");
	gEngfuncs.pfnClientCmd("bind rshift ch_menu");
	CVAR_CREATE("ch_antiflash", "0", FCVAR_ARCHIVE);
	gHUD.AddHudElem(this);
	return 1;
}

int CHudESP::VidInit()
{
	AddTouchButtons();
	return 1;
}

// ---------------------------------------------------------------- helpers

static float Cv(const char *name)
{
	return gEngfuncs.pfnGetCvarFloat(name);
}

static void GetColor(const char *cvar, const char *def, int &r, int &g, int &b)
{
	int rr = 255, gg = 255, bb = 255;
	const char *s = gEngfuncs.pfnGetCvarString(cvar);
	if (!s || sscanf(s, "%d %d %d", &rr, &gg, &bb) != 3)
		sscanf(def, "%d %d %d", &rr, &gg, &bb);
	if (rr < 0) rr = 0;
	if (gg < 0) gg = 0;
	if (bb < 0) bb = 0;
	if (rr > 255) rr = 255;
	if (gg > 255) gg = 255;
	if (bb > 255) bb = 255;
	r = rr;
	g = gg;
	b = bb;
}

static bool W2S(const Vector &world, int &x, int &y)
{
	float s[3];
	// WorldToScreen возвращает 1, если точка за спиной
	if (gEngfuncs.pTriAPI->WorldToScreen((float *)&world, s))
		return false;

	x = (int)((1.0f + s[0]) * 0.5f * ScreenWidth);
	y = (int)((1.0f - s[1]) * 0.5f * ScreenHeight);
	return true;
}

static void Rect(int x, int y, int w, int h, int r, int g, int b, int a)
{
	if (w <= 0 || h <= 0)
		return;
	if (x > ScreenWidth || y > ScreenHeight || x + w < 0 || y + h < 0)
		return;
	FillRGBABlend(x, y, w, h, r, g, b, a);
}

static void DrawBox(int x1, int y1, int x2, int y2, int r, int g, int b)
{
	Rect(x1, y1, x2 - x1, 1, r, g, b, 255);
	Rect(x1, y2, x2 - x1, 1, r, g, b, 255);
	Rect(x1, y1, 1, y2 - y1, r, g, b, 255);
	Rect(x2, y1, 1, y2 - y1, r, g, b, 255);
}

static void DrawLine(int x0, int y0, int x1, int y1, int r, int g, int b)
{
	int dx = x1 - x0;
	int dy = y1 - y0;
	int adx = dx < 0 ? -dx : dx;
	int ady = dy < 0 ? -dy : dy;
	int steps = (adx > ady ? adx : ady) / 3;
	if (steps < 1)
		steps = 1;
	if (steps > 600)
		return; // слишком длинная, цель далеко за экраном

	for (int i = 0; i <= steps; i++)
	{
		int x = x0 + dx * i / steps;
		int y = y0 + dy * i / steps;
		Rect(x, y, g_LineW, g_LineW, r, g, b, 200);
	}
}

static void DrawCircle(int cx, int cy, int radius, int r, int g, int b)
{
	if (radius < 2)
		return;
	const int seg = 72;
	for (int i = 0; i < seg; i++)
	{
		float a = (float)i * 2.0f * PI_F / (float)seg;
		int x = cx + (int)(cosf(a) * radius);
		int y = cy + (int)(sinf(a) * radius);
		Rect(x, y, 2, 2, r, g, b, 200);
	}
}

static void DrawText(int x, int y, const char *text, int r, int g, int b)
{
	gEngfuncs.pfnDrawSetTextColor(r / 255.0f, g / 255.0f, b / 255.0f);
	gEngfuncs.pfnDrawConsoleString(x, y, (char *)text);
}

static float NormalizeAngle(float a)
{
	while (a > 180.0f) a -= 360.0f;
	while (a < -180.0f) a += 360.0f;
	return a;
}

static void CalcAngles(const Vector &eye, const Vector &target, float &yaw, float &pitch)
{
	Vector d = target - eye;
	float dist2d = sqrtf(d.x * d.x + d.y * d.y);
	yaw = atan2f(d.y, d.x) * 180.0f / PI_F;
	pitch = -atan2f(d.z, dist2d) * 180.0f / PI_F;
}

// угловое расстояние от направления взгляда до точки
static float AngDiff(const Vector &eye, const Vector &p, const Vector &cur, float &dy, float &dp)
{
	float y, pt;
	CalcAngles(eye, p, y, pt);
	dy = NormalizeAngle(y - cur.y);
	dp = NormalizeAngle(pt - cur.x);
	return sqrtf(dy * dy + dp * dp);
}

// Видна ли точка: луч от глаз до точки не должен упереться в стену. slack = допуск в юнитах.
static bool IsVisible(const Vector &eye, const Vector &target, float slack)
{
	Vector s = eye;
	Vector e = target;
	pmtrace_t *tr = gEngfuncs.PM_TraceLine((float *)&s, (float *)&e, 0, 2, -1);
	if (!tr)
		return true;

	float dist = (target - eye).Length();
	return tr->fraction * dist >= dist - slack;
}

// Кэш на кадр для каждого игрока (ESP и список не гоняют лучи по нескольку раз)
static bool IsVisibleP(int i, const Vector &eye, const Vector &target)
{
	static float stamp[MAX_PLAYERS + 1];
	static bool val[MAX_PLAYERS + 1];

	float t = gEngfuncs.GetClientTime();
	bool ok = i >= 0 && i <= MAX_PLAYERS;
	if (ok && stamp[i] == t)
		return val[i];

	bool v = IsVisible(eye, target, 24.0f);
	if (ok)
	{
		stamp[i] = t;
		val[i] = v;
	}
	return v;
}

static Vector GetEye(cl_entity_t *local)
{
	float vh[3] = { 0.0f, 0.0f, 17.0f };
	gEngfuncs.pEventAPI->EV_LocalPlayerViewheight(vh);
	return local->origin + Vector(vh[0], vh[1], vh[2]);
}

// Запасная точка (если кости не пришли): по высоте от origin
static Vector AimPointFallback(cl_entity_t *ent)
{
	int bone = (int)Cv("ch_aim_bone");
	float z;
	switch (bone)
	{
	case 0: z = 18.0f; break;
	case 1: z = 12.0f; break;
	case 2: z = 5.0f; break;
	case 3: z = -2.0f; break;
	case 4: z = 12.0f; break;
	default: z = Cv("ch_aim_z"); break;
	}
	if (ent->curstate.usehull == 1)
		z -= 6.0f; // присел
	return ent->origin + Vector(0.0f, 0.0f, z);
}

// Точка для проверки видимости в ESP/списке: голова по костям, иначе по высоте
static Vector HeadPoint(int i, cl_entity_t *ent)
{
	Vector p;
	if (HasBones(i) && HbGroupPoint(i, 1, p))
		return p;
	return ent->origin + Vector(0.0f, 0.0f, ent->curstate.usehull == 1 ? 12.0f : 18.0f);
}

// Выбор точки наводки по хитбоксам. ch_aim_bone: 0 голова, 1 шея, 2 грудь, 3 живот,
// 4 = среди ВСЕХ хитбоксов тот, что ближе всего к прицелу (и виден).
// Возвращает false, если нужна видимость, а цель закрыта.
static bool ChooseAimPoint(int i, cl_entity_t *ent, const Vector &eye, const Vector &cur, bool needVis, Vector &out, float &diff, float &dyOut, float &dpOut)
{
	int mode = g_ModeOverride >= 0 ? g_ModeOverride : (int)Cv("ch_aim_bone");
	g_PickHb = -1;

	if (HasBones(i) && mode >= 0 && mode != 5 && mode <= 7)
	{
		espbones_t &b = g_Bones[i];

		// 6 = случайная кость: голова с шансом ch_aim_head_chance, иначе грудь/живот; перебрасывается по таймеру
		if (mode == 6)
		{
			static float nextRoll = 0.0f;
			static int rollGroup = 1;
			float tnow = gEngfuncs.GetClientTime();
			if (tnow >= nextRoll)
			{
				float rt = Cv("ch_aim_rand_time");
				if (rt < 0.1f)
					rt = 0.1f;
				nextRoll = tnow + rt;
				if (Com_RandomFloat(0.0f, 100.0f) < Cv("ch_aim_head_chance"))
					rollGroup = 1;
				else
					rollGroup = Com_RandomLong(0, 1) ? 2 : 3;
			}
			Vector p;
			if (!HbGroupPoint(i, rollGroup, p))
				return false;
			if (needVis && !IsVisible(eye, p, 6.0f))
				return false;
			g_PickHb = HbGroupIndex(i, rollGroup);
			out = p;
			diff = AngDiff(eye, p, cur, dyOut, dpOut);
			return true;
		}

		if (mode == 4 || mode == 7)
		{
			bool found = false;
			float best = 99999.0f;
			int bestJ = -1;
			for (int j = 0; j < b.numHb; j++)
			{
				if (mode == 7 && b.hbGroup[j] != 2 && b.hbGroup[j] != 3)
					continue; // только тело
				float dy, dp;
				float d = AngDiff(eye, b.hb[j], cur, dy, dp);
				if (d >= best)
					continue;
				if (needVis && !IsVisible(eye, b.hb[j], 6.0f))
					continue;
				best = d;
				bestJ = j;
				out = b.hb[j];
				dyOut = dy;
				dpOut = dp;
				found = true;
			}
			g_PickHb = bestJ;
			diff = best;
			return found;
		}

		Vector p;
		bool ok = false;
		if (mode == 0)
			ok = HbGroupPoint(i, 1, p);
		else if (mode == 1)
		{
			Vector h, c;
			if (HbGroupPoint(i, 1, h) && HbGroupPoint(i, 2, c))
			{
				p = h * 0.6f + c * 0.4f;
				ok = true;
			}
		}
		else if (mode == 2)
			ok = HbGroupPoint(i, 2, p);
		else if (mode == 3)
			ok = HbGroupPoint(i, 3, p);

		if (ok)
		{
			if (needVis && !IsVisible(eye, p, 6.0f))
				return false;
			g_PickHb = HbGroupIndex(i, mode == 3 ? 3 : (mode == 2 ? 2 : 1));
			out = p;
			diff = AngDiff(eye, p, cur, dyOut, dpOut);
			return true;
		}
	}

	// кости не пришли: старый способ по высоте
	Vector p = AimPointFallback(ent);
	if (needVis && !IsVisibleP(i, eye, p))
		return false;
	out = p;
	diff = AngDiff(eye, p, cur, dyOut, dpOut);
	return true;
}

// Лежит ли какая-нибудь видимая часть тела в пределах tol градусов от прицела
static bool OnCrosshair(int i, cl_entity_t *ent, const Vector &eye, const Vector &cur, float tol)
{
	float dy, dp;
	if (HasBones(i))
	{
		espbones_t &b = g_Bones[i];
		for (int j = 0; j < b.numHb; j++)
		{
			if (AngDiff(eye, b.hb[j], cur, dy, dp) > tol)
				continue;
			if (IsVisible(eye, b.hb[j], 6.0f))
				return true;
		}
		return false;
	}

	Vector p = AimPointFallback(ent);
	if (AngDiff(eye, p, cur, dy, dp) > tol)
		return false;
	return IsVisibleP(i, eye, p);
}

static cl_entity_t *GetPlayer(int i, cl_entity_t *local, bool needFresh)
{
	if (i == local->index)
		return NULL;

	cl_entity_t *ent = gEngfuncs.GetEntityByIndex(i);
	if (!ent || !ent->player)
		return NULL;
	if (g_PlayerExtraInfo[i].dead)
		return NULL;
	if (needFresh && ent->curstate.messagenum < local->curstate.messagenum)
		return NULL;
	return ent;
}

static bool IsEnemy(int i, cl_entity_t *local)
{
	return g_PlayerExtraInfo[i].teamnumber != g_PlayerExtraInfo[local->index].teamnumber;
}

static bool HoldingSniper()
{
	cl_entity_t *vm = gEngfuncs.GetViewModel();
	if (!vm || !vm->model)
		return false;
	const char *n = vm->model->name;
	return strstr(n, "v_awp") || strstr(n, "v_scout") || strstr(n, "v_g3sg1") || strstr(n, "v_sg550");
}

static bool ViewModelHas(const char *a)
{
	cl_entity_t *vm = gEngfuncs.GetViewModel();
	if (!vm || !vm->model)
		return false;
	return strstr(vm->model->name, a) != NULL;
}

static bool HoldingGrenade()
{
	return ViewModelHas("v_hegrenade") || ViewModelHas("v_flashbang") || ViewModelHas("v_smokegrenade");
}

// Сила компенсации отдачи для текущего класса оружия
static float RcsScale()
{
	const char *cls = NULL;
	if (ViewModelHas("v_ak47") || ViewModelHas("v_m4a1") || ViewModelHas("v_aug") || ViewModelHas("v_sg552") ||
		ViewModelHas("v_famas") || ViewModelHas("v_galil"))
		cls = "ch_rcs_rifle";
	else if (ViewModelHas("v_mp5") || ViewModelHas("v_p90") || ViewModelHas("v_ump45") || ViewModelHas("v_mac10") ||
		ViewModelHas("v_tmp"))
		cls = "ch_rcs_smg";
	else if (ViewModelHas("v_usp") || ViewModelHas("v_glock18") || ViewModelHas("v_p228") || ViewModelHas("v_deagle") ||
		ViewModelHas("v_elite") || ViewModelHas("v_fiveseven"))
		cls = "ch_rcs_pistol";
	else if (HoldingSniper())
		cls = "ch_rcs_sniper";
	else if (ViewModelHas("v_m3") || ViewModelHas("v_xm1014"))
		cls = "ch_rcs_shotgun";
	else if (ViewModelHas("v_m249"))
		cls = "ch_rcs_mg";

	if (cls)
	{
		float v = Cv(cls);
		if (v >= 0.0f)
			return v;
	}
	return Cv("ch_rcs_scale");
}

// ---------------------------------------------------------------- aim

// Только при sv_cheats 1.
void CHudESP::DoAim()
{
	if (Cv("ch_aim") == 0.0f)
		return;
	if (Cv("sv_cheats") == 0.0f)
		return;

	// режим «по кнопке»: аим работает только пока зажата +ch_aimkey
	if (Cv("ch_aim_hold") != 0.0f && !g_AimKeyDown)
		return;

	bool always = Cv("ch_aim_always") != 0.0f;
	if (!always && !(gHUD.m_iKeyBits & IN_ATTACK) && Cv("ch_aim_hold") == 0.0f)
		return;

	cl_entity_t *local = gEngfuncs.GetLocalPlayer();
	if (!local)
		return;

	Vector eye = GetEye(local);

	Vector cur;
	gEngfuncs.GetViewAngles((float *)&cur);

	float maxFov = Cv("ch_aim_fov");
	float smooth = Cv("ch_aim_smooth");
	if (smooth < 1.0f)
		smooth = 1.0f;
	bool needVis = Cv("ch_aim_vis") != 0.0f;
	bool byDist = Cv("ch_aim_prio") != 0.0f;

	float bestScore = 99999.0f;
	float bestDP = 0.0f, bestDY = 0.0f;
	bool found = false;
	int bestPlayer = 0, bestHb = -1;

	// тихий аим может целиться в другую кость, чем обычный (ch_silent_bone, -1 = та же)
	g_ModeOverride = -1;
	if (Cv("ch_aim_silent") != 0.0f && Cv("ch_silent_bone") >= 0.0f)
		g_ModeOverride = (int)Cv("ch_silent_bone");

	int maxClients = gEngfuncs.GetMaxClients();
	for (int i = 1; i <= maxClients; i++)
	{
		cl_entity_t *ent = GetPlayer(i, local, true);
		if (!ent || !IsEnemy(i, local))
			continue;

		Vector target;
		float diff, dy, dp;
		if (!ChooseAimPoint(i, ent, eye, cur, needVis, target, diff, dy, dp))
			continue;
		if (diff > maxFov)
			continue;
		int pickHb = g_PickHb;

		float score = byDist ? (target - eye).Length() : diff;
		if (score >= bestScore)
			continue;

		bestScore = score;
		bestDY = dy;
		bestDP = dp;
		bestPlayer = i;
		bestHb = pickHb;
		found = true;
	}

	g_ModeOverride = -1;

	static float reactSince = -1.0f;
	if (!found)
	{
		reactSince = -1.0f;
		return;
	}
	{
		float tn = gEngfuncs.GetClientTime();
		if (reactSince < 0.0f)
			reactSince = tn;
		if ((tn - reactSince) * 1000.0f < Cv("ch_aim_react"))
			return;
	}

	g_AimPlayer = bestPlayer;
	g_AimHb = bestHb;
	g_AimTime = gEngfuncs.GetClientTime();

	// случайный сдвиг прицела
	float jit = Cv("ch_aim_jitter");
	if (jit > 0.0f)
	{
		bestDY += Com_RandomFloat(-jit, jit);
		bestDP += Com_RandomFloat(-jit, jit);
	}

	if (Cv("ch_aim_silent") != 0.0f)
	{
		g_SilentPitch = cur.x + bestDP;
		g_SilentYaw = cur.y + bestDY;
		g_SilentTime = gEngfuncs.GetClientTime();
		return;
	}

	Vector na;
	float stepP = bestDP / smooth;
	float stepY = bestDY / smooth;

	// предел скорости наводки (град/сек)
	float ms = Cv("ch_aim_maxspeed");
	if (ms > 0.0f)
	{
		static float lastAim = -1.0f;
		float tnow = gEngfuncs.GetClientTime();
		float dt = tnow - lastAim;
		if (lastAim < 0.0f || dt > 0.1f || dt <= 0.0f)
			dt = 0.016f;
		lastAim = tnow;
		float lim = ms * dt;
		float len = sqrtf(stepP * stepP + stepY * stepY);
		if (len > lim && len > 0.0f)
		{
			stepP *= lim / len;
			stepY *= lim / len;
		}
	}

	na.x = cur.x + stepP;
	na.y = cur.y + stepY;
	na.z = 0.0f;

	if (na.x > 89.0f) na.x = 89.0f;
	if (na.x < -89.0f) na.x = -89.0f;

	gEngfuncs.SetViewAngles((float *)&na);
}

// ---------------------------------------------------------------- createmove: rcs, silent, trigger, bhop...

static float Dot3(const Vector &a, const Vector &b)
{
	return a.x * b.x + a.y * b.y + a.z * b.z;
}

// Луч выстрела против ориентированных хитбоксов врагов (оценка: разброс и сервер не учитываются)
static bool RayHitsEnemy(const Vector &eye, const Vector &dir, float maxDist, cl_entity_t *local)
{
	int maxClients = gEngfuncs.GetMaxClients();
	for (int i = 1; i <= maxClients; i++)
	{
		cl_entity_t *ent = GetPlayer(i, local, true);
		if (!ent || !IsEnemy(i, local) || !HasBones(i))
			continue;
		espbones_t &b = g_Bones[i];
		for (int j = 0; j < b.numHb; j++)
		{
			Vector c0 = b.hbc[j][0];
			Vector ex = b.hbc[j][1] - c0;
			Vector ey = b.hbc[j][2] - c0;
			Vector ez = b.hbc[j][4] - c0;
			float lx = Dot3(ex, ex), ly = Dot3(ey, ey), lz = Dot3(ez, ez);
			if (lx < 0.0001f || ly < 0.0001f || lz < 0.0001f)
				continue;
			Vector rel = eye - c0;
			float o[3] = { Dot3(rel, ex) / lx, Dot3(rel, ey) / ly, Dot3(rel, ez) / lz };
			float d[3] = { Dot3(dir, ex) / lx, Dot3(dir, ey) / ly, Dot3(dir, ez) / lz };
			float tmin = 0.0f, tmax = maxDist;
			bool ok = true;
			for (int a = 0; a < 3 && ok; a++)
			{
				if (fabsf(d[a]) < 1e-9f)
				{
					if (o[a] < 0.0f || o[a] > 1.0f)
						ok = false;
				}
				else
				{
					float t1 = (0.0f - o[a]) / d[a];
					float t2 = (1.0f - o[a]) / d[a];
					if (t1 > t2)
					{
						float tmp = t1;
						t1 = t2;
						t2 = tmp;
					}
					if (t1 > tmin) tmin = t1;
					if (t2 < tmax) tmax = t2;
					if (tmin > tmax)
						ok = false;
				}
			}
			if (ok)
				return true;
		}
	}
	return false;
}

// Вызывается из CL_CreateMove (input.cpp). Только при sv_cheats 1.
void ESP_CreateMove(struct usercmd_s *cmd)
{
	if (!cmd)
		return;

	// пока открыто меню: камера и движение стоят
	if (g_MenuOpen)
	{
		cmd->viewangles[0] = g_MenuAng[0];
		cmd->viewangles[1] = g_MenuAng[1];
		gEngfuncs.SetViewAngles(g_MenuAng);
		cmd->forwardmove = 0.0f;
		cmd->sidemove = 0.0f;
		cmd->upmove = 0.0f;
		cmd->buttons &= ~(IN_ATTACK | IN_ATTACK2 | IN_JUMP | IN_DUCK);
		return;
	}

	if (Cv("sv_cheats") == 0.0f)
		return;

	cl_entity_t *local = gEngfuncs.GetLocalPlayer();
	if (!local)
		return;

	float now = gEngfuncs.GetClientTime();

	// --- выстрелы: трассеры и оценочное попадание (луч выстрела против хитбоксов) ---
	if ((Cv("ch_tracers") != 0.0f || Cv("ch_hitsound") != 0.0f || Cv("ch_hitmarker") != 0.0f) && (cmd->buttons & IN_ATTACK))
	{
		static float lastShot = -1.0f;
		if (now - lastShot > 0.06f)
		{
			lastShot = now;
			Vector ang(cmd->viewangles[0] + g_EspPunch[0] * 2.0f, cmd->viewangles[1] + g_EspPunch[1] * 2.0f, 0.0f);
			Vector fwd, right, up;
			gEngfuncs.pfnAngleVectors((float *)&ang, (float *)&fwd, (float *)&right, (float *)&up);
			Vector eye = GetEye(local);
			Vector end = eye + fwd * 4096.0f;
			pmtrace_t *tr = gEngfuncs.PM_TraceLine((float *)&eye, (float *)&end, 0, 2, -1);
			Vector hit = tr ? Vector(tr->endpos[0], tr->endpos[1], tr->endpos[2]) : end;

			if (Cv("ch_tracers") != 0.0f)
			{
				tracer_t &t = g_Tracers[g_TracerPos];
				g_TracerPos = (g_TracerPos + 1) % 16;
				t.a = eye + fwd * 12.0f + right * 6.0f - up * 5.0f;
				t.b = hit;
				t.t = now;
			}

			if (Cv("ch_hitsound") != 0.0f || Cv("ch_hitmarker") != 0.0f)
			{
				float wall = tr ? tr->fraction * 4096.0f : 4096.0f;
				if (RayHitsEnemy(eye, fwd, wall, local))
				{
					g_HitTime = now;
					if (Cv("ch_hitsound") != 0.0f)
						PlayCh("ch_hitsound_file", "", (int)Cv("ch_hitsound"), g_HitSnd);
				}
			}
		}
	}

	// --- компенсация отдачи (RCS): гасим прирост punchangle, пока стреляем ---
	{
		static float lastPunch[2] = { 0.0f, 0.0f };
		if (Cv("ch_rcs") != 0.0f && (cmd->buttons & IN_ATTACK))
		{
			float k = RcsScale();
			cmd->viewangles[0] -= (g_EspPunch[0] - lastPunch[0]) * k;
			cmd->viewangles[1] -= (g_EspPunch[1] - lastPunch[1]) * k;
			gEngfuncs.SetViewAngles(cmd->viewangles);
		}
		lastPunch[0] = g_EspPunch[0];
		lastPunch[1] = g_EspPunch[1];
	}

	// --- тихий аим: углы цели только в команде, с учётом отдачи ---
	if (Cv("ch_aim_silent") != 0.0f && Cv("ch_aim") != 0.0f && (cmd->buttons & IN_ATTACK) &&
		(now - g_SilentTime) < 0.1f)
	{
		float k = (Cv("ch_rcs") != 0.0f) ? RcsScale() : 0.0f;
		float p = g_SilentPitch - g_EspPunch[0] * k;
		if (p > 89.0f) p = 89.0f;
		if (p < -89.0f) p = -89.0f;
		cmd->viewangles[0] = p;
		cmd->viewangles[1] = g_SilentYaw - g_EspPunch[1] * k;
	}

	// --- земля / высота над землёй (для бхопа, автострейфа, автоприседа, автостопа) ---
	bool duckhop = Cv("ch_duckhop") != 0.0f;
	bool bhop = Cv("ch_bhop") != 0.0f || duckhop;
	bool strafe = Cv("ch_autostrafe") != 0.0f;
	bool duck = Cv("ch_autoduck") != 0.0f || duckhop;
	bool stop = Cv("ch_autostop") != 0.0f;
	bool ducktap = Cv("ch_ducktap") != 0.0f;

	bool onGround = true;
	float groundDist = 0.0f;
	if (bhop || strafe || duck || stop || ducktap)
	{
		// хулом (а не точкой): у стен и краёв центр игрока уже над пустотой, а ноги ещё стоят
		Vector start = local->origin;
		Vector end = start - Vector(0.0f, 0.0f, 64.0f);
		int hull = (local->curstate.usehull == 1) ? 1 : 0;
		pmtrace_t *tr = gEngfuncs.PM_TraceLine((float *)&start, (float *)&end, 0, hull, -1);
		if (tr)
		{
			groundDist = tr->fraction * 64.0f;
			onGround = tr->startsolid || groundDist <= 2.0f;
		}
	}

	bool jumpHeld = (cmd->buttons & IN_JUMP) != 0;

	// --- автострейф: в воздухе боковое движение по повороту мыши ---
	static float lastYaw = 0.0f;
	{
		float d = NormalizeAngle(cmd->viewangles[1] - lastYaw);
		lastYaw = cmd->viewangles[1];

		if (strafe && jumpHeld && !onGround)
		{
			float side = Cv("cl_sidespeed");
			if (side < 1.0f)
				side = 400.0f;
			if (d > 0.05f)
				cmd->sidemove = -side;
			else if (d < -0.05f)
				cmd->sidemove = side;
		}
	}

	// --- автобхоп ---
	// CS прыгает только по НОВОМУ нажатию (в pm_shared проверяется oldbuttons & IN_JUMP), поэтому:
	// в воздухе кнопка отпущена, на земле нажимается, а если нажатие уже было в прошлой команде и мы всё ещё
	// "на земле" (кадр касания), один кадр отпускаем, чтобы следующее нажатие снова было новым.
	if (bhop && jumpHeld)
	{
		static bool sentJump = false;
		if (onGround)
		{
			if (sentJump)
			{
				cmd->buttons &= ~IN_JUMP;
				sentJump = false;
			}
			else
			{
				cmd->buttons |= IN_JUMP;
				sentJump = true;
			}
		}
		else
		{
			cmd->buttons &= ~IN_JUMP;
			sentJump = false;
		}
	}

	// --- ducktap: в кадр приземления одно приседание ---
	{
		static bool wasAir = false;
		if (ducktap && onGround && wasAir)
			cmd->buttons |= IN_DUCK;
		wasAir = !onGround;
	}

	// --- автоприсед: в воздухе приседаем, перед землёй встаём ---
	if (duck && !onGround)
	{
		float h = Cv("ch_autoduck_h");
		if (groundDist > h)
			cmd->buttons |= IN_DUCK;
		else
			cmd->buttons &= ~IN_DUCK;
	}

	// --- автостоп: при стрельбе на земле гасим движение (разброс от скорости меньше) ---
	if (stop && onGround && (cmd->buttons & IN_ATTACK))
	{
		cmd->forwardmove = 0.0f;
		cmd->sidemove = 0.0f;
		cmd->upmove = 0.0f;
	}

	// --- автоброс гранаты на сохранённой точке ---
	{
		static int luState = 0;
		static float luT = 0.0f, luPit = 0.0f, luYaw = 0.0f;
		bool active = Cv("ch_lu_auto") != 0.0f && HoldingGrenade();
		int near = 0;
		float np = 0.0f, ny = 0.0f;
		if (active)
		{
			for (int n = 1; n <= 8; n++)
			{
				char nm[16];
				snprintf(nm, sizeof(nm), "ch_lu%d", n);
				const char *sv = gEngfuncs.pfnGetCvarString(nm);
				float ox, oy, oz, pp, yy;
				if (!sv || sscanf(sv, "%f %f %f %f %f", &ox, &oy, &oz, &pp, &yy) != 5)
					continue;
				float dx = local->origin.x - ox, dy = local->origin.y - oy, dz = local->origin.z - oz;
				if (sqrtf(dx * dx + dy * dy) < 12.0f && fabsf(dz) < 24.0f)
				{
					near = n;
					np = pp;
					ny = yy;
					break;
				}
			}
		}
		float spd = sqrtf(g_Vel.x * g_Vel.x + g_Vel.y * g_Vel.y);
		if (luState == 0 && near && spd < 25.0f)
		{
			luState = 1;
			luT = now;
			luPit = np;
			luYaw = ny;
		}
		if (luState == 1 || luState == 2)
		{
			cmd->viewangles[0] = luPit;
			cmd->viewangles[1] = luYaw;
			gEngfuncs.SetViewAngles(cmd->viewangles);
			if (luState == 1)
			{
				cmd->buttons |= IN_ATTACK;
				if (now - luT > 0.35f)
				{
					luState = 2;
					luT = now;
				}
			}
			else
			{
				cmd->buttons &= ~IN_ATTACK;
				if (now - luT > 0.3f)
					luState = 3;
			}
		}
		else if (luState == 3 && !near)
			luState = 0;
	}

	// --- триггербот ---
	if (Cv("ch_trigger") != 0.0f)
	{
		Vector eye = GetEye(local);
		Vector cur;
		cur.x = cmd->viewangles[0];
		cur.y = cmd->viewangles[1];
		cur.z = 0.0f;

		float maxDiff = Cv("ch_trigger_fov");
		if (maxDiff < 0.5f)
			maxDiff = 0.5f;

		bool fire = false;
		int maxClients = gEngfuncs.GetMaxClients();
		for (int i = 1; i <= maxClients && !fire; i++)
		{
			cl_entity_t *ent = GetPlayer(i, local, true);
			if (!ent || !IsEnemy(i, local))
				continue;
			if (OnCrosshair(i, ent, eye, cur, maxDiff))
				fire = true;
		}

		// снайперки стреляют только после зума; при ch_autoscope сами зумят
		if (fire && HoldingSniper() && gHUD.m_iFOV > 45)
		{
			static float lastScope = -100.0f;
			if (Cv("ch_autoscope") != 0.0f && now - lastScope > 0.5f)
			{
				cmd->buttons |= IN_ATTACK2;
				lastScope = now;
			}
			fire = false;
		}

		// задержка перед выстрелом
		{
			static float onSince = -1.0f;
			if (fire)
			{
				if (onSince < 0.0f)
					onSince = now;
				if ((now - onSince) * 1000.0f < Cv("ch_trigger_delay"))
					fire = false;
			}
			else
				onSince = -1.0f;
		}

		// через кадр, чтобы пистолеты и снайперки успевали отпускать кнопку
		static bool toggle = false;
		if (fire)
		{
			toggle = !toggle;
			if (toggle)
				cmd->buttons |= IN_ATTACK;
		}
	}

	// --- вращение (spin): угол в команде крутится, камера нет; движение пересчитывается, чтобы идти куда идёшь ---
	if (Cv("ch_spin") != 0.0f && !(cmd->buttons & IN_ATTACK))
	{
		static float spinOff = 0.0f;
		float dt = cmd->msec > 0 ? (float)cmd->msec / 1000.0f : 0.016f;
		float dir = Cv("ch_spin_dir") < 0.0f ? -1.0f : 1.0f;
		spinOff = NormalizeAngle(spinOff + Cv("ch_spin_speed") * dir * dt);

		float rad = spinOff * PI_F / 180.0f;
		float fm = cmd->forwardmove, sm = cmd->sidemove;
		cmd->viewangles[1] = NormalizeAngle(cmd->viewangles[1] + spinOff);
		cmd->forwardmove = fm * cosf(rad) - sm * sinf(rad);
		cmd->sidemove = fm * sinf(rad) + sm * cosf(rad);
	}
}

// ---------------------------------------------------------------- draw parts

static void UpdateLocalVel(cl_entity_t *local)
{
	static Vector last;
	static float lastT = -1.0f;
	float t = gEngfuncs.GetClientTime();
	if (lastT >= 0.0f && t > lastT)
	{
		float dt = t - lastT;
		Vector d = local->origin - last;
		if (dt > 0.0005f && dt < 0.2f && d.Length() < 500.0f)
			g_Vel = g_Vel * 0.5f + d * (0.5f / dt);
	}
	last = local->origin;
	lastT = t;
}

static void DrawFpsPing(cl_entity_t *local)
{
	static float fps = 60.0f;
	static float lastT = -1.0f;
	float t = gEngfuncs.GetClientTime();
	if (lastT >= 0.0f && t > lastT)
		fps = fps * 0.95f + (1.0f / (t - lastT)) * 0.05f;
	lastT = t;

	hud_player_info_t info;
	memset(&info, 0, sizeof(info));
	gEngfuncs.pfnGetPlayerInfo(local->index, &info);

	char text[48];
	snprintf(text, sizeof(text), "FPS %d  PING %d", (int)fps, (int)info.ping);
	DrawText(ScreenWidth - 150, 8, text, 255, 255, 255);
}

static void DrawSpeed()
{
	float spd = sqrtf(g_Vel.x * g_Vel.x + g_Vel.y * g_Vel.y);
	char text[32];
	snprintf(text, sizeof(text), "%d", (int)spd);
	int len = (int)strlen(text);
	int x = ScreenWidth / 2;
	int y = ScreenHeight - 70;
	DrawText(x - len * 4, y, text, 255, 255, 255);

	int w = 120;
	float k = spd / 400.0f;
	if (k > 1.0f) k = 1.0f;
	Rect(x - w / 2, y + 16, w, 3, 0, 0, 0, 150);
	Rect(x - w / 2, y + 16, (int)(w * k), 3, spd > 270.0f ? 0 : 255, spd > 270.0f ? 255 : 220, 60, 255);
}

// Трассеры: линия от оружия до места попадания, гаснет за 0.6 сек
static void DrawTracers()
{
	float now = gEngfuncs.GetClientTime();
	float life = Cv("ch_tracer_t");
	if (life < 0.1f) life = 0.1f;
	if (life > 3.0f) life = 3.0f;
	int w = (int)Cv("ch_tracer_w");
	if (w < 1) w = 1;
	if (w > 5) w = 5;
	int cr, cg, cb;
	GetColor("ch_tracer_col", "255 200 0", cr, cg, cb);

	g_LineW = w;
	for (int i = 0; i < 16; i++)
	{
		tracer_t &t = g_Tracers[i];
		float age = now - t.t;
		if (age < 0.0f || age > life)
			continue;
		int x0, y0, x1, y1;
		if (!W2S(t.a, x0, y0) || !W2S(t.b, x1, y1))
			continue;
		float k = 1.0f - age / life;
		DrawLine(x0, y0, x1, y1, (int)(cr * k), (int)(cg * k), (int)(cb * k));
		Rect(x1 - 2, y1 - 2, 4 + w, 4 + w, cr, cg, cb, (int)(255 * k));
	}
	g_LineW = 2;
}

// Маркер убийства: крестик в центре экрана
static void DrawHitmarker()
{
	float hage = gEngfuncs.GetClientTime() - g_HitTime;
	if (hage >= 0.0f && hage < 0.2f)
	{
		int hx = ScreenWidth / 2, hy = ScreenHeight / 2;
		for (int d = 3; d <= 8; d += 2)
		{
			Rect(hx + d, hy + d, 2, 2, 255, 255, 255, 255);
			Rect(hx - d, hy + d, 2, 2, 255, 255, 255, 255);
			Rect(hx + d, hy - d, 2, 2, 255, 255, 255, 255);
			Rect(hx - d, hy - d, 2, 2, 255, 255, 255, 255);
		}
	}

	float age = gEngfuncs.GetClientTime() - g_KillTime;
	if (age < 0.0f || age > 0.4f)
		return;
	int cx = ScreenWidth / 2, cy = ScreenHeight / 2;
	int r = 255, g = g_KillHS ? 40 : 255, b = g_KillHS ? 40 : 255;
	for (int d = 5; d <= 14; d += 3)
	{
		Rect(cx + d, cy + d, 2, 2, r, g, b, 255);
		Rect(cx - d, cy + d, 2, 2, r, g, b, 255);
		Rect(cx + d, cy - d, 2, 2, r, g, b, 255);
		Rect(cx - d, cy - d, 2, 2, r, g, b, 255);
	}
	if (g_KillHS)
		DrawText(cx - 8, cy + 22, "HS", 255, 40, 40);
}

// Траектория гранаты (приближённо: скорость броска и отскоки как в CS)
static void DrawGrenadePath(cl_entity_t *local)
{
	if (!HoldingGrenade())
		return;

	Vector va;
	gEngfuncs.GetViewAngles((float *)&va);
	float px = va.x + g_EspPunch[0];
	if (px < 0.0f)
		px = -10.0f + px * (80.0f / 90.0f);
	else
		px = -10.0f + px * (100.0f / 90.0f);
	Vector a(px, va.y + g_EspPunch[1], 0.0f);
	Vector fwd, right, up;
	gEngfuncs.pfnAngleVectors((float *)&a, (float *)&fwd, (float *)&right, (float *)&up);

	float vel = (90.0f - px) * 6.0f;
	if (vel > 750.0f)
		vel = 750.0f;

	Vector v = fwd * vel + g_Vel;
	Vector pos = GetEye(local) + fwd * 16.0f;

	float grav = Cv("sv_gravity");
	if (grav < 1.0f)
		grav = 800.0f;
	grav *= Cv("ch_gren_grav");

	const float dt = 1.0f / 60.0f;
	int px0 = 0, py0 = 0;
	bool have = W2S(pos, px0, py0);
	for (int step = 0; step < 150; step++)
	{
		v.z -= grav * dt;
		Vector np = pos + v * dt;
		pmtrace_t *tr = gEngfuncs.PM_TraceLine((float *)&pos, (float *)&np, 0, 2, -1);
		bool bounced = false;
		if (tr && tr->fraction < 1.0f)
		{
			np = Vector(tr->endpos[0], tr->endpos[1], tr->endpos[2]);
			Vector n(tr->plane.normal[0], tr->plane.normal[1], tr->plane.normal[2]);
			float d = v.x * n.x + v.y * n.y + v.z * n.z;
			v = v - n * (d * 1.3f); // backoff = 2 - friction(0.7)
			v = v * 0.9f;
			bounced = true;
		}
		pos = np;

		int x, y;
		bool ok = W2S(pos, x, y);
		if (ok && have && (step % 2 == 0 || bounced))
			DrawLine(px0, py0, x, y, 80, 255, 255);
		if (ok && bounced)
			Rect(x - 2, y - 2, 5, 5, 255, 255, 255, 255);
		if (step % 2 == 0 || bounced)
		{
			px0 = x;
			py0 = y;
			have = ok;
		}
	}
}

// Сохранённые точки для бросков
static void DrawLineups(cl_entity_t *local)
{
	for (int n = 1; n <= 8; n++)
	{
		char nm[16];
		snprintf(nm, sizeof(nm), "ch_lu%d", n);
		const char *sv = gEngfuncs.pfnGetCvarString(nm);
		float ox, oy, oz, pp, yy;
		if (!sv || sscanf(sv, "%f %f %f %f %f", &ox, &oy, &oz, &pp, &yy) != 5)
			continue;
		Vector o(ox, oy, oz - 30.0f);
		int x, y;
		if (!W2S(o, x, y))
			continue;
		float dx = local->origin.x - ox, dy = local->origin.y - oy;
		bool nearp = sqrtf(dx * dx + dy * dy) < 12.0f;
		int g = nearp ? 255 : 160;
		Rect(x - 4, y - 4, 9, 9, 255, g, 0, 200);
		char text[16];
		snprintf(text, sizeof(text), "LU %d", n);
		DrawText(x + 7, y - 6, text, 255, g, 0);
	}
}

// ---------------------------------------------------------------- меню (клавиатура: стрелки, Enter, Esc)

struct menuitem_t
{
	const char *label;
	const char *cvar; // NULL = действие
	float step, mn, mx;
	int act;  // 1..3 сохранить профиль, 11..13 загрузить, 21..23 legit-пресет, 31..33 купить набор, 41 lite-режим
	int page; // вкладка
	const char *group; // рамка с заголовком
	const char *names; // подписи значений "Off|Box|Name" (необязательно)
};

static const char *g_PageNames[] = { "AIMBOT", "TRIGGER", "VISUALS", "LEGIT", "MOVE", "MISC", "OPTIM", "CFG", "THEME" };
static const int g_PageCount = 9;
static int g_MenuTop = 0;

#define BONES "Head|Neck|Chest|Stomach|Closest|Custom Z|Random|Body"

static const menuitem_t g_MenuItems[] = {
	// ---- AIMBOT (0)
	{ "Active", "ch_aim", 1, 0, 1, 0, 0, "Aimbot", NULL },
	{ "Silent aim", "ch_aim_silent", 1, 0, 1, 0, 0, "Aimbot", NULL },
	{ "Only on key (+ch_aimkey)", "ch_aim_hold", 1, 0, 1, 0, 0, "Aimbot", NULL },
	{ "Always (no attack needed)", "ch_aim_always", 1, 0, 1, 0, 0, "Aimbot", NULL },
	{ "Visible check", "ch_aim_vis", 1, 0, 1, 0, 0, "Aimbot", NULL },
	{ "Bone", "ch_aim_bone", 1, 0, 7, 0, 0, "Target", BONES },
	{ "Silent bone (-1 = same)", "ch_silent_bone", 1, -1, 7, 0, 0, "Target", NULL },
	{ "Head chance % (Random)", "ch_aim_head_chance", 5, 0, 100, 0, 0, "Target", NULL },
	{ "FOV", "ch_aim_fov", 1, 1, 180, 0, 0, "Tuning", NULL },
	{ "Smooth", "ch_aim_smooth", 1, 1, 30, 0, 0, "Tuning", NULL },
	{ "Max speed deg/s (0=off)", "ch_aim_maxspeed", 50, 0, 1500, 0, 0, "Tuning", NULL },
	{ "Jitter deg", "ch_aim_jitter", 0.1f, 0, 5, 0, 0, "Tuning", NULL },
	{ "Reaction ms", "ch_aim_react", 10, 0, 500, 0, 0, "Tuning", NULL },
	{ "FOV circle", "ch_aim_circle", 1, 0, 1, 0, 0, "Draw", NULL },
	{ "Aimed hitbox (blue)", "ch_aim_hbox", 1, 0, 1, 0, 0, "Draw", NULL },
	// ---- TRIGGER (1)
	{ "Active", "ch_trigger", 1, 0, 1, 0, 1, "Triggerbot", NULL },
	{ "Delay ms", "ch_trigger_delay", 10, 0, 500, 0, 1, "Triggerbot", NULL },
	{ "Auto scope", "ch_autoscope", 1, 0, 1, 0, 1, "Triggerbot", NULL },
	{ "Auto stop on shot", "ch_autostop", 1, 0, 1, 0, 1, "Triggerbot", NULL },
	{ "Recoil control", "ch_rcs", 1, 0, 1, 0, 1, "Recoil", NULL },
	{ "Recoil scale", "ch_rcs_scale", 0.1f, 0, 3, 0, 1, "Recoil", NULL },
	// ---- VISUALS (2)
	{ "Active", "ch_wh", 1, 0, 2, 0, 2, "ESP", "Disabled|Box|Box+Name" },
	{ "Show team", "ch_wh_team", 1, 0, 1, 0, 2, "ESP", NULL },
	{ "Show all (not only visible)", "ch_wh_all", 1, 0, 1, 0, 2, "ESP", NULL },
	{ "Snap lines", "ch_wh_lines", 1, 0, 1, 0, 2, "ESP", NULL },
	{ "Skeleton", "ch_wh_skel", 1, 0, 1, 0, 2, "ESP", NULL },
	{ "Health (teammates)", "ch_wh_hp", 1, 0, 1, 0, 2, "ESP", NULL },
	{ "All hitboxes", "ch_wh_hbox", 1, 0, 1, 0, 2, "ESP", NULL },
	{ "Items", "ch_wh_items", 1, 0, 1, 0, 2, "World", NULL },
	{ "Bomb timer", "ch_bomb_timer", 1, 0, 1, 0, 2, "World", NULL },
	{ "Grenade path", "ch_gren_path", 1, 0, 1, 0, 2, "World", NULL },
	{ "Lineup spots", "ch_lu", 1, 0, 1, 0, 2, "World", NULL },
	{ "Radar", "ch_radar", 1, 0, 1, 0, 2, "Render", NULL },
	{ "Player list", "ch_plist", 1, 0, 1, 0, 2, "Render", NULL },
	{ "Third person", "ch_third", 1, 0, 1, 0, 2, "Render", NULL },
	{ "Third person dist", "ch_third_dist", 10, 30, 400, 0, 2, "Render", NULL },
	{ "My FOV (0=off)", "ch_fov", 5, 0, 140, 0, 2, "Render", NULL },
	{ "Antiflash", "ch_antiflash", 1, 0, 1, 0, 2, "Render", NULL },
	{ "Anti smoke", "ch_antismoke", 1, 0, 2, 0, 2, "Render", "Off|Alpha|Hidden" },
	{ "Smoke alpha", "ch_antismoke_alpha", 10, 0, 255, 0, 2, "Render", NULL },
	{ "FPS / ping", "ch_fps", 1, 0, 1, 0, 2, "Info", NULL },
	{ "Speed", "ch_speed", 1, 0, 1, 0, 2, "Info", NULL },
	{ "Bullet tracers", "ch_tracers", 1, 0, 1, 0, 2, "Tracers", NULL },
	{ "Width", "ch_tracer_w", 1, 1, 5, 0, 2, "Tracers", NULL },
	{ "Duration s", "ch_tracer_t", 0.1f, 0.1f, 3, 0, 2, "Tracers", NULL },
	// ---- LEGIT (3)
	{ "Soft", NULL, 0, 0, 0, 21, 3, "Presets", NULL },
	{ "Medium", NULL, 0, 0, 0, 22, 3, "Presets", NULL },
	{ "Strong", NULL, 0, 0, 0, 23, 3, "Presets", NULL },
	{ "Aimbot", "ch_aim", 1, 0, 1, 0, 3, "Legit aim", NULL },
	{ "Angle limit (FOV)", "ch_aim_fov", 1, 1, 180, 0, 3, "Legit aim", NULL },
	{ "Smoothness", "ch_aim_smooth", 1, 1, 30, 0, 3, "Legit aim", NULL },
	{ "Max speed deg/s", "ch_aim_maxspeed", 50, 0, 1500, 0, 3, "Legit aim", NULL },
	{ "Jitter deg", "ch_aim_jitter", 0.1f, 0, 5, 0, 3, "Legit aim", NULL },
	{ "Reaction ms", "ch_aim_react", 10, 0, 500, 0, 3, "Legit aim", NULL },
	{ "Bone", "ch_aim_bone", 1, 0, 7, 0, 3, "Legit aim", BONES },
	{ "Head chance %", "ch_aim_head_chance", 5, 0, 100, 0, 3, "Legit aim", NULL },
	{ "Visual zone (circle)", "ch_aim_circle", 1, 0, 1, 0, 3, "Legit aim", NULL },
	{ "Trigger delay ms", "ch_trigger_delay", 10, 0, 500, 0, 3, "Legit aim", NULL },
	// ---- MOVE (4)
	{ "Bhop (hold jump)", "ch_bhop", 1, 0, 1, 0, 4, "Movement", NULL },
	{ "DuckHop", "ch_duckhop", 1, 0, 1, 0, 4, "Movement", NULL },
	{ "Auto strafe", "ch_autostrafe", 1, 0, 1, 0, 4, "Movement", NULL },
	{ "Auto duck (air)", "ch_autoduck", 1, 0, 1, 0, 4, "Movement", NULL },
	{ "Duck height", "ch_autoduck_h", 2, 4, 80, 0, 4, "Movement", NULL },
	{ "Duck tap", "ch_ducktap", 1, 0, 1, 0, 4, "Movement", NULL },
	{ "Spin", "ch_spin", 1, 0, 1, 0, 4, "Spin", NULL },
	{ "Speed deg/s", "ch_spin_speed", 60, 60, 2000, 0, 4, "Spin", NULL },
	{ "Direction", "ch_spin_dir", 2, -1, 1, 0, 4, "Spin", "Left|-|Right" },
	{ "Auto throw at spot", "ch_lu_auto", 1, 0, 1, 0, 4, "Grenades", NULL },
	// ---- MISC (5)
	{ "Kill sound", "ch_killsound", 1, 0, 4, 0, 5, "Sounds", "Off|1|2|3|4" },
	{ "Hit sound (estimate)", "ch_hitsound", 1, 0, 4, 0, 5, "Sounds", "Off|1|2|3|4" },
	{ "Volume", "ch_snd_vol", 0.1f, 0, 1, 0, 5, "Sounds", NULL },
	{ "Kill marker", "ch_hitmarker", 1, 0, 1, 0, 5, "Sounds", NULL },
	{ "Auto buy each round", "ch_autobuy", 1, 0, 1, 0, 5, "Auto buy", NULL },
	{ "Set", "ch_autobuy_set", 1, 1, 3, 0, 5, "Auto buy", NULL },
	{ "Buy set 1 now", NULL, 0, 0, 0, 31, 5, "Auto buy", NULL },
	{ "Buy set 2 now", NULL, 0, 0, 0, 32, 5, "Auto buy", NULL },
	{ "Buy set 3 now", NULL, 0, 0, 0, 33, 5, "Auto buy", NULL },
	// ---- OPTIM (6)
	{ "Max ESP distance (0=off)", "ch_opt_dist", 250, 0, 8000, 0, 6, "ESP limits", NULL },
	{ "Skeleton max distance", "ch_opt_skel", 250, 0, 4000, 0, 6, "ESP limits", NULL },
	{ "Lite mode: turn heavy off", NULL, 0, 0, 0, 41, 6, "Quick", NULL },
	{ "fps_max", "fps_max", 20, 0, 300, 0, 6, "Engine", NULL },
	{ "r_decals", "r_decals", 512, 0, 4096, 0, 6, "Engine", NULL },
	// ---- CFG (7)
	{ "Save profile 1", NULL, 0, 0, 0, 1, 7, "Save", NULL },
	{ "Save profile 2", NULL, 0, 0, 0, 2, 7, "Save", NULL },
	{ "Save profile 3", NULL, 0, 0, 0, 3, 7, "Save", NULL },
	{ "Load profile 1", NULL, 0, 0, 0, 11, 7, "Load", NULL },
	{ "Load profile 2", NULL, 0, 0, 0, 12, 7, "Load", NULL },
	{ "Load profile 3", NULL, 0, 0, 0, 13, 7, "Load", NULL },
	// ---- THEME (8)
	{ "Theme", "ch_theme", 1, 0, 7, 0, 8, "Menu", "Gray|Red|Orange|Win98|Blue|Purple|Matrix|Light" },
	{ "Menu style", "ch_menustyle", 1, 0, 2, 0, 8, "Menu", "Side tabs|Top tabs|Compact" },
	{ "Touch buttons", "ch_touch", 1, 0, 1, 0, 8, "Touch (Android)", NULL },
	{ "Button size", "ch_touch_size", 0.1f, 0.5f, 2, 0, 8, "Touch (Android)", NULL },
	{ "Button opacity", "ch_touch_alpha", 15, 30, 255, 0, 8, "Touch (Android)", NULL },
};
static const int g_MenuTotal = (int)(sizeof(g_MenuItems) / sizeof(g_MenuItems[0]));

static int PageItemCount(int page)
{
	int n = 0;
	for (int i = 0; i < g_MenuTotal; i++)
		if (g_MenuItems[i].page == page)
			n++;
	return n;
}

static const menuitem_t *PageItem(int page, int idx)
{
	for (int i = 0; i < g_MenuTotal; i++)
	{
		if (g_MenuItems[i].page != page)
			continue;
		if (idx-- == 0)
			return &g_MenuItems[i];
	}
	return NULL;
}

static const char *g_ProfCvars[] = {
	"ch_wh", "ch_aim", "ch_aim_fov", "ch_aim_smooth", "ch_aim_bone", "ch_aim_z", "ch_aim_always", "ch_aim_vis",
	"ch_aim_prio", "ch_aim_circle", "ch_aim_silent", "ch_aim_maxspeed", "ch_aim_jitter", "ch_aim_head_chance",
	"ch_aim_rand_time", "ch_wh_team", "ch_wh_lines", "ch_wh_all", "ch_wh_hp", "ch_wh_skel", "ch_wh_items",
	"ch_bomb_timer", "ch_plist", "ch_radar", "ch_trigger", "ch_trigger_fov", "ch_trigger_delay", "ch_autoscope",
	"ch_bhop", "ch_autostrafe", "ch_autoduck", "ch_ducktap", "ch_autostop", "ch_fov", "ch_rcs", "ch_rcs_scale",
	"ch_antiflash", "ch_tracers", "ch_hitmarker", "ch_fps", "ch_speed", "ch_gren_path", "ch_lu", "ch_lu_auto",
	"ch_silent_bone", "ch_aim_hbox", "ch_wh_hbox",
	"ch_aim_react", "ch_aim_hold", "ch_duckhop", "ch_spin", "ch_spin_speed", "ch_spin_dir", "ch_antismoke",
	"ch_antismoke_alpha", "ch_hitsound", "ch_killsound", "ch_snd_vol", "ch_tracer_w", "ch_tracer_t", "ch_third",
	"ch_third_dist", "ch_autobuy", "ch_autobuy_set", "ch_theme", "ch_opt_dist", "ch_opt_skel", "ch_menustyle",
};
static const int g_ProfCount = (int)(sizeof(g_ProfCvars) / sizeof(g_ProfCvars[0]));

static void ProfileSave(int n)
{
	char buf[640];
	int pos = 0;
	for (int i = 0; i < g_ProfCount && pos < (int)sizeof(buf) - 16; i++)
		pos += snprintf(buf + pos, sizeof(buf) - pos, "%g,", Cv(g_ProfCvars[i]));
	char cmd[720];
	snprintf(cmd, sizeof(cmd), "ch_prof%d \"%s\"", n, buf);
	gEngfuncs.pfnClientCmd(cmd);
	gEngfuncs.Con_Printf("ch: profile %d saved\n", n);
}

static void ProfileLoad(int n)
{
	char nm[16];
	snprintf(nm, sizeof(nm), "ch_prof%d", n);
	const char *sv = gEngfuncs.pfnGetCvarString(nm);
	if (!sv || !sv[0])
	{
		gEngfuncs.Con_Printf("ch: profile %d is empty\n", n);
		return;
	}
	const char *p = sv;
	for (int i = 0; i < g_ProfCount && *p; i++)
	{
		float v = (float)atof(p);
		gEngfuncs.Cvar_SetValue((char *)g_ProfCvars[i], v);
		while (*p && *p != ',')
			p++;
		if (*p == ',')
			p++;
	}
	gEngfuncs.Con_Printf("ch: profile %d loaded\n", n);
}

// Legit-пресеты: плавный аим с малым углом, ограничением скорости, реакцией и случайностью
static void LegitPreset(int n)
{
	struct kv_t { const char *k; float v[3]; };
	static const kv_t t[] = {
		{ "ch_aim", { 1, 1, 1 } },
		{ "ch_aim_silent", { 0, 0, 0 } },
		{ "ch_aim_vis", { 1, 1, 1 } },
		{ "ch_aim_hold", { 0, 0, 0 } },
		{ "ch_aim_bone", { 6, 6, 4 } },
		{ "ch_aim_head_chance", { 20, 40, 60 } },
		{ "ch_aim_fov", { 6, 12, 25 } },
		{ "ch_aim_smooth", { 14, 9, 5 } },
		{ "ch_aim_maxspeed", { 150, 280, 500 } },
		{ "ch_aim_jitter", { 0.5f, 0.35f, 0.2f } },
		{ "ch_aim_react", { 180, 110, 60 } },
		{ "ch_trigger_delay", { 140, 90, 50 } },
		{ "ch_rcs", { 1, 1, 1 } },
		{ "ch_aim_circle", { 1, 1, 1 } },
	};
	if (n < 1 || n > 3)
		return;
	for (size_t i = 0; i < sizeof(t) / sizeof(t[0]); i++)
		gEngfuncs.Cvar_SetValue((char *)t[i].k, t[i].v[n - 1]);
	gEngfuncs.Con_Printf("ch: legit preset %d applied\n", n);
}

static void RunBuySet(int n)
{
	if (n < 1 || n > 3)
		return;
	char nm[16];
	snprintf(nm, sizeof(nm), "ch_buy%d", n);
	const char *sv = gEngfuncs.pfnGetCvarString(nm);
	if (!sv)
		return;
	char tok[48];
	int len = 0;
	for (const char *p = sv;; p++)
	{
		if (*p == ',' || *p == 0)
		{
			tok[len] = 0;
			if (len > 0)
				gEngfuncs.pfnClientCmd(tok);
			len = 0;
			if (*p == 0)
				break;
		}
		else if (len < (int)sizeof(tok) - 1 && *p != ' ')
			tok[len++] = *p;
	}
}

// Lite-режим: выключает всё тяжёлое для слабых устройств
static void LiteMode()
{
	static const char *heavy[] = { "ch_wh_skel", "ch_wh_hbox", "ch_wh_lines", "ch_wh_items", "ch_radar", "ch_plist",
		"ch_tracers", "ch_gren_path", "ch_lu", "ch_aim_circle", "ch_aim_hbox", "ch_fps", "ch_speed" };
	for (size_t i = 0; i < sizeof(heavy) / sizeof(heavy[0]); i++)
		gEngfuncs.Cvar_SetValue((char *)heavy[i], 0.0f);
	gEngfuncs.Cvar_SetValue("ch_opt_dist", 1500.0f);
	gEngfuncs.Con_Printf("ch: lite mode on\n");
}

void ESP_MenuKey(int key)
{
	if (key == 27) // Esc
	{
		g_MenuOpen = false;
		return;
	}
	if (key == 140 || key == 141) // вкладки
	{
		g_MenuPage = (g_MenuPage + (key == 141 ? 1 : g_PageCount - 1)) % g_PageCount;
		g_MenuSel = 0;
		return;
	}
	int count = PageItemCount(g_MenuPage);
	if (count <= 0)
		return;
	if (g_MenuSel >= count)
		g_MenuSel = 0;
	if (key == 128) // вверх
	{
		g_MenuSel = (g_MenuSel + count - 1) % count;
		return;
	}
	if (key == 129) // вниз
	{
		g_MenuSel = (g_MenuSel + 1) % count;
		return;
	}

	const menuitem_t *itp = PageItem(g_MenuPage, g_MenuSel);
	if (!itp)
		return;
	const menuitem_t &it = *itp;
	if (!it.cvar)
	{
		if (key == 13 || key == 131)
		{
			if (it.act == 41)
				LiteMode();
			else if (it.act >= 31)
				RunBuySet(it.act - 30);
			else if (it.act >= 21)
				LegitPreset(it.act - 20);
			else if (it.act >= 11)
				ProfileLoad(it.act - 10);
			else
				ProfileSave(it.act);
		}
		return;
	}

	float v = Cv(it.cvar);
	if (key == 130) // влево
		v -= it.step;
	else if (key == 131) // вправо
		v += it.step;
	else if (key == 13) // Enter: по кругу
	{
		v += it.step;
		if (v > it.mx + 0.0001f)
			v = it.mn;
	}
	if (v < it.mn) v = it.mn;
	if (v > it.mx) v = it.mx;
	gEngfuncs.Cvar_SetValue((char *)it.cvar, v);
}

struct theme_t
{
	int bg[4], frame[3], tab[3], tabsel[3], accent[3], box[3], text[3];
};

static const theme_t g_Themes[8] = {
	// серая
	{ { 62, 62, 62, 230 }, { 135, 135, 135 }, { 48, 48, 48 }, { 92, 92, 92 }, { 70, 210, 70 }, { 34, 34, 34 }, { 235, 235, 235 } },
	// красная
	{ { 140, 40, 40, 235 }, { 205, 100, 100 }, { 125, 32, 32 }, { 72, 16, 16 }, { 255, 215, 215 }, { 98, 24, 24 }, { 245, 235, 235 } },
	// оранжевая (классика)
	{ { 0, 0, 0, 205 }, { 255, 160, 0 }, { 18, 18, 18 }, { 150, 95, 0 }, { 255, 160, 0 }, { 40, 40, 40 }, { 255, 255, 255 } },
	// Win98
	{ { 192, 192, 192, 250 }, { 90, 90, 90 }, { 175, 175, 175 }, { 225, 225, 255 }, { 0, 0, 128 }, { 255, 255, 255 }, { 0, 0, 0 } },
	// Blue
	{ { 22, 40, 78, 235 }, { 70, 130, 220 }, { 16, 28, 58 }, { 40, 90, 175 }, { 90, 180, 255 }, { 10, 20, 44 }, { 230, 240, 255 } },
	// Purple
	{ { 48, 24, 78, 235 }, { 160, 100, 230 }, { 36, 16, 60 }, { 100, 55, 170 }, { 220, 150, 255 }, { 26, 12, 44 }, { 245, 232, 255 } },
	// Matrix
	{ { 0, 14, 0, 235 }, { 0, 190, 0 }, { 0, 24, 0 }, { 0, 90, 0 }, { 0, 255, 70 }, { 0, 8, 0 }, { 120, 255, 120 } },
	// Light
	{ { 235, 235, 238, 245 }, { 150, 150, 160 }, { 215, 215, 222 }, { 255, 255, 255 }, { 40, 130, 235 }, { 250, 250, 252 }, { 30, 30, 34 } },
};

static int TextW(const char *t)
{
	int w = 0, h = 0;
	if (gEngfuncs.pfnDrawConsoleStringLen)
		gEngfuncs.pfnDrawConsoleStringLen(t, &w, &h);
	else
		w = (int)strlen(t) * 8;
	return w;
}

static const char *EnumName(const char *names, int idx, char *buf, int sz)
{
	int cur = 0;
	const char *p = names;
	const char *st = p;
	for (;; p++)
	{
		if (*p == '|' || *p == 0)
		{
			if (cur == idx)
			{
				int n = (int)(p - st);
				if (n > sz - 1) n = sz - 1;
				memcpy(buf, st, n);
				buf[n] = 0;
				return buf;
			}
			cur++;
			if (*p == 0)
				break;
			st = p + 1;
		}
	}
	buf[0] = 0;
	return buf;
}

struct mrow_t
{
	int item;          // индекс в странице, -1 = заголовок группы
	const char *group;
};

static void DrawMenu()
{
	if (!g_MenuOpen)
		return;

	int ti = (int)Cv("ch_theme");
	if (ti < 0 || ti > 7) ti = 0;
	const theme_t &T = g_Themes[ti];

	int count = PageItemCount(g_MenuPage);
	if (g_MenuSel >= count)
		g_MenuSel = 0;

	// строки страницы: заголовки групп + пункты
	mrow_t rl[160];
	int nrows = 0, selRow = 0, ic = 0;
	const char *lastGroup = NULL;
	for (int i = 0; i < g_MenuTotal && nrows < 156; i++)
	{
		const menuitem_t &m = g_MenuItems[i];
		if (m.page != g_MenuPage)
			continue;
		if (!lastGroup || strcmp(lastGroup, m.group) != 0)
		{
			rl[nrows].item = -1;
			rl[nrows].group = m.group;
			nrows++;
			lastGroup = m.group;
		}
		if (ic == g_MenuSel)
			selRow = nrows;
		rl[nrows].item = ic++;
		rl[nrows].group = m.group;
		nrows++;
	}

	int rowH = 15;
	{
		int w = 0, h = 0;
		if (gEngfuncs.pfnDrawConsoleStringLen)
		{
			gEngfuncs.pfnDrawConsoleStringLen("Ag", &w, &h);
			if (h + 3 > rowH) rowH = h + 3;
		}
	}
	const int vis = 14;
	if (selRow < g_MenuTop)
		g_MenuTop = (selRow > 0 && rl[selRow - 1].item < 0) ? selRow - 1 : selRow;
	if (selRow >= g_MenuTop + vis)
		g_MenuTop = selRow - vis + 1;
	if (g_MenuTop > nrows - vis) g_MenuTop = nrows - vis;
	if (g_MenuTop < 0) g_MenuTop = 0;

	int style = (int)Cv("ch_menustyle");
	if (style < 0 || style > 2) style = 0;
	const int gap = 4;
	int tabW = 92, panW = 410;
	int tabH = rowH + 12;
	int panH = vis * rowH + 12;
	if (style == 1)
	{
		tabW = 62;
		panW = tabW * g_PageCount;
	}
	else if (style == 2)
		panW = 380;

	int totW, totH, px, panTop;
	int x0, y0;
	if (style == 0)
	{
		totH = g_PageCount * tabH;
		if (totH < panH) totH = panH;
		totW = tabW + gap + panW;
	}
	else
	{
		totW = panW;
		totH = tabH + gap + panH;
	}
	x0 = ScreenWidth / 2 - totW / 2;
	if (x0 < 2) x0 = 2;
	y0 = ScreenHeight / 2 - totH / 2 - 8;
	if (y0 < 2) y0 = 2;

	if (style == 0)
	{
		px = x0 + tabW + gap;
		panTop = y0;
		for (int pg = 0; pg < g_PageCount; pg++)
		{
			bool cur = pg == g_MenuPage;
			int ty = y0 + pg * tabH;
			const int *c = cur ? T.tabsel : T.tab;
			Rect(x0, ty, tabW, tabH - 1, c[0], c[1], c[2], 235);
			if (cur)
				Rect(x0, ty, 3, tabH - 1, T.accent[0], T.accent[1], T.accent[2], 255);
			DrawBox(x0, ty, x0 + tabW, ty + tabH - 1, T.frame[0], T.frame[1], T.frame[2]);
			const char *nm = g_PageNames[pg];
			DrawText(x0 + (tabW - TextW(nm)) / 2, ty + (tabH - rowH) / 2 + 2, nm, T.text[0], T.text[1], T.text[2]);
		}
	}
	else if (style == 1)
	{
		px = x0;
		panTop = y0 + tabH + gap;
		for (int pg = 0; pg < g_PageCount; pg++)
		{
			bool cur = pg == g_MenuPage;
			int tx = x0 + pg * tabW;
			const int *c = cur ? T.tabsel : T.tab;
			Rect(tx, y0, tabW - 1, tabH, c[0], c[1], c[2], 235);
			if (cur)
				Rect(tx, y0 + tabH - 3, tabW - 1, 3, T.accent[0], T.accent[1], T.accent[2], 255);
			DrawBox(tx, y0, tx + tabW - 1, y0 + tabH, T.frame[0], T.frame[1], T.frame[2]);
			const char *nm = g_PageNames[pg];
			DrawText(tx + (tabW - TextW(nm)) / 2, y0 + (tabH - rowH) / 2 + 2, nm, T.text[0], T.text[1], T.text[2]);
		}
	}
	else
	{
		// компактный: одна полоса "< ВКЛАДКА >" над панелью
		px = x0;
		panTop = y0 + tabH + gap;
		Rect(x0, y0, panW, tabH, T.tabsel[0], T.tabsel[1], T.tabsel[2], 240);
		DrawBox(x0, y0, x0 + panW, y0 + tabH, T.frame[0], T.frame[1], T.frame[2]);
		char hb[64];
		snprintf(hb, sizeof(hb), "<   %s   >   %d/%d", g_PageNames[g_MenuPage], g_MenuPage + 1, g_PageCount);
		DrawText(x0 + (panW - TextW(hb)) / 2, y0 + (tabH - rowH) / 2 + 2, hb, T.text[0], T.text[1], T.text[2]);
	}
	y0 = panTop;

	// панель
	Rect(px, y0, panW, panH, T.bg[0], T.bg[1], T.bg[2], T.bg[3]);
	DrawBox(px, y0, px + panW, y0 + panH, T.frame[0], T.frame[1], T.frame[2]);

	// рамки групп
	int runStart = -1;
	for (int r = 0; r <= vis; r++)
	{
		int row = g_MenuTop + r;
		bool end = (r == vis) || row >= nrows;
		bool hdr = !end && rl[row].item < 0;
		if (runStart < 0 && !end)
			runStart = r;
		else if (runStart >= 0 && (end || hdr))
		{
			int yA = y0 + 6 + runStart * rowH + rowH / 2;
			int yB = y0 + 6 + r * rowH - 2;
			if (yB > yA + 4)
				DrawBox(px + 6, yA, px + panW - 6, yB, T.frame[0], T.frame[1], T.frame[2]);
			runStart = end ? -1 : r;
		}
	}

	// содержимое
	for (int r = 0; r < vis && g_MenuTop + r < nrows; r++)
	{
		const mrow_t &mr = rl[g_MenuTop + r];
		int ry = y0 + 6 + r * rowH;

		if (mr.item < 0)
		{
			Rect(px + 12, ry + 1, TextW(mr.group) + 8, rowH - 2, T.bg[0], T.bg[1], T.bg[2], 255);
			DrawText(px + 16, ry + 2, mr.group, T.text[0], T.text[1], T.text[2]);
			continue;
		}

		const menuitem_t *itp = PageItem(g_MenuPage, mr.item);
		if (!itp)
			continue;
		const menuitem_t &it = *itp;
		bool sel = mr.item == g_MenuSel;
		if (sel)
			Rect(px + 9, ry, panW - 18, rowH, 255, 255, 255, 45);

		int rx = px + panW - 18;
		if (!it.cvar)
		{
			int bw = TextW(it.label) + 24;
			if (bw < 140) bw = 140;
			Rect(px + 20, ry + 1, bw, rowH - 2, T.box[0], T.box[1], T.box[2], 255);
			DrawBox(px + 20, ry + 1, px + 20 + bw, ry + rowH - 1, sel ? 255 : T.frame[0], sel ? 255 : T.frame[1], sel ? 255 : T.frame[2]);
			DrawText(px + 20 + (bw - TextW(it.label)) / 2, ry + 2, it.label, T.text[0], T.text[1], T.text[2]);
			continue;
		}

		DrawText(px + 20, ry + 2, it.label, T.text[0], T.text[1], T.text[2]);
		float v = Cv(it.cvar);
		bool isBool = it.mn == 0.0f && it.mx == 1.0f && !it.names;
		if (isBool)
		{
			int s = rowH - 4;
			Rect(rx - s, ry + 2, s, s, T.box[0], T.box[1], T.box[2], 255);
			DrawBox(rx - s, ry + 2, rx, ry + 2 + s, sel ? 255 : T.frame[0], sel ? 255 : T.frame[1], sel ? 255 : T.frame[2]);
			if (v != 0.0f)
				Rect(rx - s + 2, ry + 4, s - 3, s - 3, T.accent[0], T.accent[1], T.accent[2], 255);
		}
		else
		{
			char buf[48];
			if (it.names)
				EnumName(it.names, (int)(v - it.mn + 0.5f), buf, sizeof(buf));
			else
				snprintf(buf, sizeof(buf), "%g", v);
			int bw = 104;
			Rect(rx - bw, ry + 1, bw, rowH - 2, T.box[0], T.box[1], T.box[2], 255);
			DrawBox(rx - bw, ry + 1, rx, ry + rowH - 1, sel ? 255 : T.frame[0], sel ? 255 : T.frame[1], sel ? 255 : T.frame[2]);
			DrawText(rx - bw + (bw - TextW(buf)) / 2, ry + 2, buf, T.text[0], T.text[1], T.text[2]);
		}
	}

	// подсказка
	int hy = y0 + panH + 4;
	DrawText(px, hy, "Q/E tabs   arrows/WASD move   Enter toggle   Esc close", 200, 200, 200);
	if (Cv("sv_cheats") == 0.0f)
		DrawText(px, hy + rowH, "sv_cheats is 0: features are OFF", 255, 70, 70);
}

// ---------------------------------------------------------------- консольные команды

static void Cmd_MUp() { if (g_MenuOpen) ESP_MenuKey(128); }
static void Cmd_MDown() { if (g_MenuOpen) ESP_MenuKey(129); }
static void Cmd_MLeft() { if (g_MenuOpen) ESP_MenuKey(130); }
static void Cmd_MRight() { if (g_MenuOpen) ESP_MenuKey(131); }
static void Cmd_MOk() { if (g_MenuOpen) ESP_MenuKey(13); }

static void Cmd_MPrev() { if (g_MenuOpen) ESP_MenuKey(140); }
static void Cmd_MNext() { if (g_MenuOpen) ESP_MenuKey(141); }
static void Cmd_AimKeyDown() { g_AimKeyDown = true; }
static void Cmd_AimKeyUp() { g_AimKeyDown = false; }

// ch_toggle <настройка>: переключает любую ch_* настройку 0/1 (для горячих клавиш: bind f2 "ch_toggle ch_aim")
static void Cmd_Toggle()
{
	if (gEngfuncs.Cmd_Argc() < 2)
		return;
	const char *name = gEngfuncs.Cmd_Argv(1);
	if (strncmp(name, "ch_", 3) != 0)
		return;
	gEngfuncs.Cvar_SetValue((char *)name, Cv(name) != 0.0f ? 0.0f : 1.0f);
}

static void Cmd_LegitPreset()
{
	LegitPreset(gEngfuncs.Cmd_Argc() > 1 ? atoi(gEngfuncs.Cmd_Argv(1)) : 1);
}

static void Cmd_Buy()
{
	if (Cv("sv_cheats") == 0.0f)
		return;
	RunBuySet(gEngfuncs.Cmd_Argc() > 1 ? atoi(gEngfuncs.Cmd_Argv(1)) : (int)Cv("ch_autobuy_set"));
}

// ---------------------------------------------------------------- экранные кнопки (Android)

struct tbtn_t
{
	const char *name, *tex, *cmd;
	float x1, y1, x2, y2;
	bool nav; // показывается только при открытом меню
};

static const tbtn_t g_TBtns[] = {
	{ "ch_b_menu", "touch/gfx/cmdmenu", "ch_menu", 0.62f, 0.000f, 0.70f, 0.142f, false },
	{ "ch_b_aim", "touch/gfx/attack", "+ch_aimkey", 0.70f, 0.000f, 0.78f, 0.142f, false },
	{ "ch_b_up", "touch/gfx/plus", "ch_m_up", 0.60f, 0.360f, 0.68f, 0.500f, true },
	{ "ch_b_down", "touch/gfx/minus", "ch_m_down", 0.60f, 0.520f, 0.68f, 0.660f, true },
	{ "ch_b_left", "touch/gfx/left", "ch_m_left", 0.52f, 0.440f, 0.60f, 0.580f, true },
	{ "ch_b_right", "touch/gfx/right", "ch_m_right", 0.68f, 0.440f, 0.76f, 0.580f, true },
	{ "ch_b_ok", "touch/gfx/use", "ch_m_ok", 0.78f, 0.440f, 0.86f, 0.580f, true },
	{ "ch_b_prev", "touch/gfx/left", "ch_m_prev", 0.52f, 0.260f, 0.60f, 0.400f, true },
	{ "ch_b_next", "touch/gfx/right", "ch_m_next", 0.68f, 0.260f, 0.76f, 0.400f, true },
};
static const int g_TBtnCount = (int)(sizeof(g_TBtns) / sizeof(g_TBtns[0]));

static float g_TouchSize = -1.0f;
static float g_TouchAlpha = -1.0f;
static int g_TouchMenuState = -1;

static void AddTouchButtons()
{
	if (!g_iMobileAPIVersion || !gMobileAPI.pfnTouchAddClientButton)
		return;

	float sz = Cv("ch_touch_size");
	if (sz < 0.5f) sz = 0.5f;
	if (sz > 2.0f) sz = 2.0f;
	float al = Cv("ch_touch_alpha");
	if (al < 30.0f) al = 30.0f;
	if (al > 255.0f) al = 255.0f;
	unsigned char color[4] = { 255, 255, 255, (unsigned char)al };

	for (int i = 0; i < g_TBtnCount; i++)
	{
		const tbtn_t &b = g_TBtns[i];
		if (gMobileAPI.pfnTouchRemoveButton)
			gMobileAPI.pfnTouchRemoveButton(b.name);
		if (Cv("ch_touch") == 0.0f)
			continue;
		float cx = (b.x1 + b.x2) * 0.5f, cy = (b.y1 + b.y2) * 0.5f;
		float hw = (b.x2 - b.x1) * 0.5f * sz, hh = (b.y2 - b.y1) * 0.5f * sz;
		gMobileAPI.pfnTouchAddClientButton(b.name, b.tex, b.cmd, cx - hw, cy - hh, cx + hw, cy + hh, color, 2, 1.0f, 0);
		if (b.nav && gMobileAPI.pfnTouchHideButtons)
			gMobileAPI.pfnTouchHideButtons(b.name, g_MenuOpen ? 0 : 1);
	}
	g_TouchSize = Cv("ch_touch_size");
	g_TouchAlpha = Cv("ch_touch_alpha");
	g_TouchMenuState = g_MenuOpen ? 1 : 0;
}

// перерисовать кнопки при смене размера/прозрачности и показывать стрелки только при открытом меню
static void UpdateTouchButtons()
{
	if (!g_iMobileAPIVersion || !gMobileAPI.pfnTouchAddClientButton)
		return;
	if (g_TouchSize != Cv("ch_touch_size") || g_TouchAlpha != Cv("ch_touch_alpha"))
	{
		AddTouchButtons();
		return;
	}
	int st = g_MenuOpen ? 1 : 0;
	if (st != g_TouchMenuState && gMobileAPI.pfnTouchHideButtons)
	{
		for (int i = 0; i < g_TBtnCount; i++)
			if (g_TBtns[i].nav)
				gMobileAPI.pfnTouchHideButtons(g_TBtns[i].name, st ? 0 : 1);
		g_TouchMenuState = st;
	}
}

static void Cmd_Menu()
{
	g_MenuOpen = !g_MenuOpen;
	if (g_MenuOpen)
		gEngfuncs.GetViewAngles(g_MenuAng);
}

static void Cmd_QuickSwitch()
{
	gEngfuncs.pfnClientCmd("slot2");
	float d = Cv("ch_qs_delay");
	if (d < 0.02f)
		d = 0.02f;
	g_QsTime = gEngfuncs.GetClientTime() + d;
	g_QsPending = true;
}

static void Cmd_LuSave()
{
	cl_entity_t *local = gEngfuncs.GetLocalPlayer();
	if (!local)
		return;
	int n = 0;
	if (gEngfuncs.Cmd_Argc() > 1)
		n = atoi(gEngfuncs.Cmd_Argv(1));
	if (n < 1 || n > 8)
	{
		for (n = 1; n <= 8; n++)
		{
			char nm[16];
			snprintf(nm, sizeof(nm), "ch_lu%d", n);
			const char *sv = gEngfuncs.pfnGetCvarString(nm);
			if (!sv || !sv[0])
				break;
		}
		if (n > 8)
			n = 8;
	}
	Vector va;
	gEngfuncs.GetViewAngles((float *)&va);
	char cmd[128];
	snprintf(cmd, sizeof(cmd), "ch_lu%d \"%.0f %.0f %.0f %.1f %.1f\"", n, local->origin.x, local->origin.y, local->origin.z, va.x, va.y);
	gEngfuncs.pfnClientCmd(cmd);
	gEngfuncs.Con_Printf("ch: lineup %d saved\n", n);
}

static void Cmd_LuClear()
{
	int n = 0;
	if (gEngfuncs.Cmd_Argc() > 1)
		n = atoi(gEngfuncs.Cmd_Argv(1));
	for (int i = 1; i <= 8; i++)
	{
		if (n != 0 && i != n)
			continue;
		char cmd[32];
		snprintf(cmd, sizeof(cmd), "ch_lu%d \"\"", i);
		gEngfuncs.pfnClientCmd(cmd);
	}
}

static void Cmd_ProfSave()
{
	int n = gEngfuncs.Cmd_Argc() > 1 ? atoi(gEngfuncs.Cmd_Argv(1)) : 1;
	if (n < 1 || n > 5)
		n = 1;
	ProfileSave(n);
}

static void Cmd_ProfLoad()
{
	int n = gEngfuncs.Cmd_Argc() > 1 ? atoi(gEngfuncs.Cmd_Argv(1)) : 1;
	if (n < 1 || n > 5)
		n = 1;
	ProfileLoad(n);
}

// ch_bot add | kick | kickall | freeze | unfreeze | raw <любая команда>
static void Cmd_Bot()
{
	if (gEngfuncs.Cmd_Argc() < 2)
	{
		gEngfuncs.Con_Printf("ch_bot add|kick|kickall|freeze|unfreeze|raw <cmd>\n");
		return;
	}
	const char *a = gEngfuncs.Cmd_Argv(1);
	if (!strcmp(a, "add"))
		gEngfuncs.pfnClientCmd("yb add");
	else if (!strcmp(a, "kick"))
		gEngfuncs.pfnClientCmd("yb kick");
	else if (!strcmp(a, "kickall"))
		gEngfuncs.pfnClientCmd("yb kickall");
	else if (!strcmp(a, "freeze"))
		gEngfuncs.pfnClientCmd("bot_stop 1");
	else if (!strcmp(a, "unfreeze"))
		gEngfuncs.pfnClientCmd("bot_stop 0");
	else if (!strcmp(a, "raw"))
	{
		char cmd[200] = "";
		for (int i = 2; i < gEngfuncs.Cmd_Argc(); i++)
		{
			strncat(cmd, gEngfuncs.Cmd_Argv(i), sizeof(cmd) - strlen(cmd) - 2);
			strncat(cmd, " ", sizeof(cmd) - strlen(cmd) - 1);
		}
		gEngfuncs.pfnClientCmd(cmd);
	}
}

// Рамка хитбокса (3D-параллелепипед по углам, с поворотом кости)
static void DrawHbBox(int i, int j, int r, int g, int b)
{
	espbones_t &bn = g_Bones[i];
	int sx[8], sy[8];
	bool ok[8];
	for (int k = 0; k < 8; k++)
		ok[k] = W2S(bn.hbc[j][k], sx[k], sy[k]);
	for (int a = 0; a < 8; a++)
	{
		for (int bit = 1; bit <= 4; bit <<= 1)
		{
			if (a & bit)
				continue;
			int c = a | bit;
			if (ok[a] && ok[c])
				DrawLine(sx[a], sy[a], sx[c], sy[c], r, g, b);
		}
	}
}

// Синие хитбоксы: ch_wh_hbox 1 = все хитбоксы врагов, ch_aim_hbox 1 = тот, в который целится аим
static void DrawHitboxes(cl_entity_t *local)
{
	bool all = Cv("ch_wh_hbox") != 0.0f;
	bool aimed = Cv("ch_aim_hbox") != 0.0f;
	if (!all && !aimed)
		return;

	int maxClients = gEngfuncs.GetMaxClients();
	if (all)
	{
		for (int i = 1; i <= maxClients; i++)
		{
			cl_entity_t *ent = GetPlayer(i, local, true);
			if (!ent || !IsEnemy(i, local) || !HasBones(i))
				continue;
			for (int j = 0; j < g_Bones[i].numHb; j++)
				DrawHbBox(i, j, 70, 110, 255);
		}
	}

	if (aimed && g_AimPlayer >= 1 && g_AimPlayer <= MAX_PLAYERS && g_AimHb >= 0 &&
		(gEngfuncs.GetClientTime() - g_AimTime) < 0.25f && HasBones(g_AimPlayer) && g_AimHb < g_Bones[g_AimPlayer].numHb)
	{
		DrawHbBox(g_AimPlayer, g_AimHb, 0, 190, 255);
		int x, y;
		if (W2S(g_Bones[g_AimPlayer].hb[g_AimHb], x, y))
			Rect(x - 3, y - 3, 7, 7, 0, 190, 255, 255);
	}
}

// Круг, показывающий радиус захвата аима (ch_aim_fov)
static void DrawFovCircle()
{
	if (Cv("ch_aim_circle") == 0.0f)
		return;

	float aimFov = Cv("ch_aim_fov");
	if (aimFov > 80.0f)
		aimFov = 80.0f;
	float fov = gHUD.m_iFOV > 0 ? (float)gHUD.m_iFOV : 90.0f;

	float k = tanf(aimFov * PI_F / 180.0f) / tanf(fov * 0.5f * PI_F / 180.0f);
	int radius = (int)(k * ScreenWidth * 0.5f);
	if (radius > ScreenWidth)
		radius = ScreenWidth;

	DrawCircle(ScreenWidth / 2, ScreenHeight / 2, radius, 255, 255, 255);
}

// Радар слева по центру экрана. Вверх = куда смотришь.
static void DrawRadar(cl_entity_t *local)
{
	if (Cv("ch_radar") == 0.0f)
		return;

	int size = (int)Cv("ch_radar_size");
	if (size < 60) size = 60;
	if (size > 400) size = 400;
	float range = Cv("ch_radar_range");
	if (range < 200.0f) range = 200.0f;
	bool showTeam = Cv("ch_wh_team") != 0.0f;
	bool all = Cv("ch_wh_all") != 0.0f;

	int x0 = 10;
	int y0 = ScreenHeight / 2 - size / 2;
	int cx = x0 + size / 2;
	int cy = y0 + size / 2;

	Rect(x0, y0, size, size, 0, 0, 0, 110);
	Rect(x0, y0, size, 1, 200, 200, 200, 255);
	Rect(x0, y0 + size - 1, size, 1, 200, 200, 200, 255);
	Rect(x0, y0, 1, size, 200, 200, 200, 255);
	Rect(x0 + size - 1, y0, 1, size, 200, 200, 200, 255);
	Rect(cx, y0, 1, size, 120, 120, 120, 120);
	Rect(x0, cy, size, 1, 120, 120, 120, 120);

	Vector va;
	gEngfuncs.GetViewAngles((float *)&va);
	float rad = va.y * PI_F / 180.0f;
	float cs = cosf(rad);
	float sn = sinf(rad);

	float scale = ((float)size * 0.5f - 4.0f) / range;

	int maxClients = gEngfuncs.GetMaxClients();
	for (int i = 1; i <= maxClients; i++)
	{
		cl_entity_t *ent = GetPlayer(i, local, !all);
		if (!ent)
			continue;

		bool enemy = IsEnemy(i, local);
		if (!enemy && !showTeam)
			continue;

		Vector d = ent->origin - local->origin;
		float fwd = d.x * cs + d.y * sn;
		float right = d.x * sn - d.y * cs;

		// у края радара прижимаем точку, чтобы видеть направление
		float len = sqrtf(fwd * fwd + right * right);
		if (len > range)
		{
			fwd = fwd * range / len;
			right = right * range / len;
		}

		int px = cx + (int)(right * scale);
		int py = cy - (int)(fwd * scale);

		int r = enemy ? 255 : 0;
		int g = enemy ? 50 : 255;
		int b = 50;
		Rect(px - 2, py - 2, 5, 5, r, g, b, 255);
	}

	// ты
	Rect(cx - 2, cy - 2, 5, 5, 255, 255, 255, 255);
}

// Цвет игрока: свой / виден / за стеной
static void PlayerColor(int i, cl_entity_t *ent, cl_entity_t *local, const Vector &eye, int &r, int &g, int &b)
{
	if (!IsEnemy(i, local))
		GetColor("ch_col_team", "0 255 50", r, g, b);
	else if (IsVisibleP(i, eye, HeadPoint(i, ent)))
		GetColor("ch_col_vis", "255 255 0", r, g, b);
	else
		GetColor("ch_col_hid", "255 50 50", r, g, b);
}

// Боксы, имена, линии, скелет, HP-полоски.
static void DrawEsp(cl_entity_t *local, int mode)
{
	Vector eye = GetEye(local);
	bool showTeam = Cv("ch_wh_team") != 0.0f;
	bool lines = Cv("ch_wh_lines") != 0.0f;
	bool all = Cv("ch_wh_all") != 0.0f;
	bool skel = Cv("ch_wh_skel") != 0.0f;
	bool hp = Cv("ch_wh_hp") != 0.0f;

	int maxClients = gEngfuncs.GetMaxClients();
	float optDist = Cv("ch_opt_dist");
	float optSkel = Cv("ch_opt_skel");

	for (int i = 1; i <= maxClients; i++)
	{
		cl_entity_t *ent = GetPlayer(i, local, !all);
		if (!ent)
			continue;

		bool enemy = IsEnemy(i, local);
		if (!enemy && !showTeam)
			continue;

		float dist = (ent->origin - local->origin).Length();
		if (optDist > 0.0f && dist > optDist)
			continue;

		int r, g, b;
		PlayerColor(i, ent, local, eye, r, g, b);

		// скелет по костям
		if (skel && (optSkel <= 0.0f || dist <= optSkel) && HasBones(i))
		{
			espbones_t &bn = g_Bones[i];
			for (int k = 0; k < bn.numBones; k++)
			{
				int p = bn.parent[k];
				if (p < 0 || p >= bn.numBones)
					continue;
				int x0, y0, x1, y1;
				if (!W2S(bn.bone[k], x0, y0) || !W2S(bn.bone[p], x1, y1))
					continue;
				DrawLine(x0, y0, x1, y1, r, g, b);
			}
		}

		Vector head = ent->origin + Vector(0.0f, 0.0f, ent->curstate.usehull == 1 ? 20.0f : 36.0f);
		Vector feet = ent->origin - Vector(0.0f, 0.0f, 36.0f);

		int hx, hy, fx, fy;
		if (!W2S(head, hx, hy) || !W2S(feet, fx, fy))
			continue;

		int h = fy - hy;
		if (h < 4)
			continue;
		int w = h / 2;

		if (mode >= 1)
			DrawBox(hx - w / 2, hy, hx + w / 2, fy, r, g, b);

		// полоска здоровья слева от бокса: берётся то, что игра присылает клиенту
		if (hp)
		{
			int health = g_PlayerExtraInfo[i].health;
			if (health > 0)
			{
				if (health > 100)
					health = 100;
				int bx = hx - w / 2 - 5;
				Rect(bx - 1, hy - 1, 5, h + 3, 0, 0, 0, 160);
				int fill = h * health / 100;
				int hr = 255 - health * 255 / 100;
				int hg = health * 255 / 100;
				Rect(bx, fy - fill, 3, fill, hr, hg, 0, 255);
			}
		}

		if (lines && enemy)
			DrawLine(ScreenWidth / 2, ScreenHeight, fx, fy, r, g, b);

		if (mode >= 2)
		{
			hud_player_info_t info;
			memset(&info, 0, sizeof(info));
			gEngfuncs.pfnGetPlayerInfo(i, &info);

			float dist = (ent->origin - local->origin).Length() / 39.37f; // юниты -> метры
			char text[96];
			snprintf(text, sizeof(text), "%s [%dm]", info.name ? info.name : "?", (int)dist);
			DrawText(hx - w / 2, hy - 14, text, r, g, b);
		}
	}
}

// ---------------------------------------------------------------- items + bomb

static float g_BombStart = -1.0f; // когда увидели заложенную бомбу

static void DrawItems(cl_entity_t *local, bool items, bool bomb)
{
	float range = Cv("ch_wh_items_range");
	if (range < 100.0f)
		range = 100.0f;
	float now = gEngfuncs.GetClientTime();

	int startIdx = gEngfuncs.GetMaxClients() + 1;
	for (int i = startIdx; i < 900; i++)
	{
		cl_entity_t *ent = gEngfuncs.GetEntityByIndex(i);
		if (!ent || !ent->model)
			continue;
		if (ent->curstate.messagenum < local->curstate.messagenum)
			continue;

		const char *mn = ent->model->name;
		if (!mn || strncmp(mn, "models/w_", 9) != 0)
			continue;

		bool planted = strstr(mn, "w_c4") != NULL;
		bool dropbomb = strstr(mn, "w_backpack") != NULL;

		if (planted && bomb && (g_BombStart < 0.0f || now - g_BombStart > Cv("mp_c4timer") + 10.0f))
			g_BombStart = now;

		if (!items)
			continue;

		float dist = (ent->origin - local->origin).Length();
		if (dist > range && !planted && !dropbomb)
			continue;

		int x, y;
		if (!W2S(ent->origin, x, y))
			continue;

		char label[64];
		const char *name = mn + 9;
		int n = 0;
		while (name[n] && name[n] != '.' && n < 40)
		{
			label[n] = name[n];
			n++;
		}
		label[n] = 0;
		if (planted)
			snprintf(label, sizeof(label), "C4 PLANTED");
		else if (dropbomb)
			snprintf(label, sizeof(label), "C4 (dropped)");

		int r = 80, g = 200, b = 255;
		if (planted || dropbomb)
		{
			r = 255; g = 60; b = 60;
		}

		Rect(x - 2, y - 2, 5, 5, r, g, b, 255);

		char text[96];
		snprintf(text, sizeof(text), "%s [%dm]", label, (int)(dist / 39.37f));
		DrawText(x + 5, y - 6, text, r, g, b);
	}

	// таймер бомбы по центру сверху
	if (bomb && g_BombStart >= 0.0f)
	{
		float total = Cv("mp_c4timer");
		if (total < 1.0f)
			total = 45.0f;
		float left = total - (now - g_BombStart);
		if (left < -3.0f)
		{
			g_BombStart = -1.0f;
		}
		else if (left >= 0.0f)
		{
			char text[48];
			snprintf(text, sizeof(text), "C4: %.1f s", left);
			int len = (int)strlen(text);
			int r = left > 10.0f ? 255 : 255;
			int g = left > 10.0f ? 220 : 60;
			DrawText(ScreenWidth / 2 - len * 4, 40, text, r, g, 60);
		}
	}
}

// ---------------------------------------------------------------- список игроков

static void DrawPlayerList(cl_entity_t *local)
{
	Vector eye = GetEye(local);
	bool showTeam = Cv("ch_wh_team") != 0.0f;

	int x = ScreenWidth - 230;
	int y = 70;
	int maxClients = gEngfuncs.GetMaxClients();

	DrawText(x, y - 16, "PLAYERS", 255, 255, 255);
	for (int i = 1; i <= maxClients; i++)
	{
		cl_entity_t *ent = GetPlayer(i, local, false);
		if (!ent)
			continue;
		bool enemy = IsEnemy(i, local);
		if (!enemy && !showTeam)
			continue;

		int r, g, b;
		PlayerColor(i, ent, local, eye, r, g, b);

		hud_player_info_t info;
		memset(&info, 0, sizeof(info));
		gEngfuncs.pfnGetPlayerInfo(i, &info);

		float dist = (ent->origin - local->origin).Length() / 39.37f;
		int health = g_PlayerExtraInfo[i].health;

		char text[96];
		if (health > 0)
			snprintf(text, sizeof(text), "%.14s %dhp %dm", info.name ? info.name : "?", health, (int)dist);
		else
			snprintf(text, sizeof(text), "%.14s %dm", info.name ? info.name : "?", (int)dist);
		DrawText(x, y, text, r, g, b);
		y += 14;
		if (y > ScreenHeight - 20)
			break;
	}
}

// ---------------------------------------------------------------- draw

int CHudESP::Draw(float flTime)
{
	DoAim();
	UpdateTouchButtons();

	// отложенное возвращение на прошлое оружие (ch_qs)
	if (g_QsPending && gEngfuncs.GetClientTime() >= g_QsTime)
	{
		gEngfuncs.pfnClientCmd("lastinv");
		g_QsPending = false;
	}

	// только офлайн / с читами (меню рисуется всегда)
	if (Cv("sv_cheats") == 0.0f)
	{
		if (g_ThirdOn)
		{
			ESP_SetThirdPerson(0);
			g_ThirdOn = false;
		}
		DrawMenu();
		return 0;
	}

	// автозакупка в начале раунда (ch_autobuy 1)
	if (g_BuyAt > 0.0f && gEngfuncs.GetClientTime() >= g_BuyAt)
	{
		g_BuyAt = -1.0f;
		if (Cv("ch_autobuy") != 0.0f)
			RunBuySet((int)Cv("ch_autobuy_set"));
	}

	// вид от третьего лица (в играх с ботами штатная команда thirdperson блокируется)
	if (Cv("ch_third") != 0.0f)
	{
		float d = Cv("ch_third_dist");
		if (d < 30.0f) d = 30.0f;
		if (d > 400.0f) d = 400.0f;
		gEngfuncs.Cvar_SetValue("cam_idealdist", d);
		gEngfuncs.Cvar_SetValue("cam_idealyaw", Cv("ch_third_yaw"));
		gEngfuncs.Cvar_SetValue("cam_idealpitch", 0.0f);
		ESP_SetThirdPerson(1);
		g_ThirdOn = true;
	}
	else if (g_ThirdOn)
	{
		ESP_SetThirdPerson(0);
		g_ThirdOn = false;
	}

	// антифлеш: сбрасываем затемнение/засветку экрана
	if (Cv("ch_antiflash") != 0.0f)
	{
		screenfade_t sf;
		memset(&sf, 0, sizeof(sf));
		gEngfuncs.pfnGetScreenFade(&sf);
		if (sf.fadealpha > 0)
		{
			sf.fadealpha = 0;
			sf.fadeEnd = 0;
			sf.fadeTotalEnd = 0;
			gEngfuncs.pfnSetScreenFade(&sf);
		}
	}

	// свой FOV (когда не в прицеле)
	float cf = Cv("ch_fov");
	if (cf > 0.0f)
	{
		if (cf < 60.0f) cf = 60.0f;
		if (cf > 140.0f) cf = 140.0f;
		if (fabsf(Cv("default_fov") - cf) > 0.5f)
			gEngfuncs.Cvar_SetValue("default_fov", cf);
	}

	// ch_stamina (и ch_bhop): снимает ограничение скорости бхопа на сервере (если сервер это умеет)
	{
		static float lastStam = -1.0f;
		float st = (Cv("ch_stamina") != 0.0f || Cv("ch_bhop") != 0.0f) ? 1.0f : 0.0f;
		if (st != lastStam)
		{
			gEngfuncs.pfnClientCmd(st != 0.0f ? "sv_enablebunnyhopping 1" : "sv_enablebunnyhopping 0");
			lastStam = st;
		}
	}

	cl_entity_t *local = gEngfuncs.GetLocalPlayer();
	if (!local)
		return 0;

	DrawFovCircle();
	DrawRadar(local);

	DrawHitboxes(local);

	int mode = (int)Cv("ch_wh");
	if (mode > 0 || Cv("ch_wh_lines") != 0.0f || Cv("ch_wh_skel") != 0.0f || Cv("ch_wh_hp") != 0.0f)
		DrawEsp(local, mode);

	bool items = Cv("ch_wh_items") != 0.0f;
	bool bomb = Cv("ch_bomb_timer") != 0.0f;
	if (items || bomb)
		DrawItems(local, items, bomb);

	if (Cv("ch_plist") != 0.0f)
		DrawPlayerList(local);

	UpdateLocalVel(local);
	if (Cv("ch_fps") != 0.0f)
		DrawFpsPing(local);
	if (Cv("ch_speed") != 0.0f)
		DrawSpeed();
	if (Cv("ch_tracers") != 0.0f)
		DrawTracers();
	if (Cv("ch_hitmarker") != 0.0f)
		DrawHitmarker();
	if (Cv("ch_gren_path") != 0.0f)
		DrawGrenadePath(local);
	if (Cv("ch_lu") != 0.0f || Cv("ch_lu_auto") != 0.0f)
		DrawLineups(local);

	DrawMenu();

	return 0;
}
