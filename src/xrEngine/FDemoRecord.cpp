#include "stdafx.h"
#include "igame_level.h"
#include "x_ray.h"

#include "gamefont.h"
#include "fDemoRecord.h"
#include "xr_ioconsole.h"
#include "xr_input.h"
#include "xr_object.h"
#include "render.h"
#include "CustomHUD.h"
#include "CameraManager.h"
#include "../xrGame/UICursor.h"
#include <cstdarg>

extern BOOL g_bDisableRedText;
extern ENGINE_API BOOL bShowPauseString;
static Flags32 s_hud_flag = {0};
static Flags32 s_dev_flags = {0};

BOOL stored_weapon;
BOOL stored_cross;
BOOL stored_red_text;

CDemoRecord* xrDemoRecord = 0;
CDemoRecord::force_position CDemoRecord::g_position = { false, {0, 0, 0} };
CDemoRecord::force_direction CDemoRecord::g_direction = {false, {0, 0, 0}};

Fbox curr_lm_fbox;

void setup_lm_screenshot_matrices()
{
	psHUD_Flags.assign(0);

	// build camera matrix
	Fbox bb = curr_lm_fbox;
	bb.getcenter(Device.vCameraPosition);

	Device.vCameraDirection.set(0.f, -1.f, 0.f);
	Device.vCameraTop.set(0.f, 0.f, 1.f);
	Device.vCameraRight.set(1.f, 0.f, 0.f);
	Device.mView.build_camera_dir(Device.vCameraPosition, Device.vCameraDirection, Device.vCameraTop);

	bb.xform(Device.mView);
	// build project matrix
	Device.mProject.build_projection_ortho(bb.max.x - bb.min.x,
	                                       bb.max.y - bb.min.y,
	                                       bb.min.z,
	                                       bb.max.z);
}

Fbox get_level_screenshot_bound()
{
	Fbox res = g_pGameLevel->ObjectSpace.GetBoundingVolume();
	if (g_pGameLevel->pLevel->section_exist("level_map"))
	{
		Fvector4 res2d = g_pGameLevel->pLevel->r_fvector4("level_map", "bound_rect");
		res.min.x = res2d.x;
		res.min.z = res2d.y;

		res.max.x = res2d.z;
		res.max.z = res2d.w;
	}

	return res;
}

void _InitializeFont(CGameFont*& F, LPCSTR section, u32 flags);

void CDemoRecord::SetToast(const char* fmt, ...)
{
	va_list args;
	va_start(args, fmt);
	vsnprintf_s(m_szToast, sizeof(m_szToast), _TRUNCATE, fmt, args);
	va_end(args);
	m_fToastTimer = 2.2f;
}

void CDemoRecord::ToggleWorldPause()
{
	if (!Device.Paused())
	{
		m_bSavedPauseString = bShowPauseString;
		Device.Pause(TRUE, TRUE, TRUE, "demo_record");
		bShowPauseString = FALSE;
		m_bPausedByCam = true;
		SetToast("World: PAUSED (free-fly active)");
	}
	else
	{
		Device.Pause(FALSE, TRUE, TRUE, "demo_record");
		bShowPauseString = m_bSavedPauseString;
		m_bPausedByCam = false;
		SetToast("World: LIVE");
	}
}

void CDemoRecord::ToggleHudHidden()
{
	if (!m_bHudHidden)
	{
		m_SavedHudFlags.assign(psHUD_Flags);
		psHUD_Flags.assign(0);
		m_bHudHidden = true;
		SetToast("HUD: Hidden");
	}
	else
	{
		psHUD_Flags.assign(m_SavedHudFlags);
		m_bHudHidden = false;
		SetToast("HUD: Visible");
	}
}

CDemoRecord::CDemoRecord(const char* name, float life_time, BOOL return_ctrl_inputs) : CEffectorCam(cefDemo, life_time/*,FALSE*/)
{
	stored_red_text = g_bDisableRedText;
	g_bDisableRedText = TRUE;
	m_iLMScreenshotFragment = -1;
	m_b_redirect_input_to_level = false;
	isInputBlocked = FALSE;
	pDemoRecords = nullptr;

	// UE5-style Debug Camera defaults
	m_RealTimer.Start();
	m_fLastRealTime = 0.f;
	m_fFlySpeed = 10.f;
	m_fDefaultFov = clampr(Device.fFOV > 10.f ? Device.fFOV : 75.f, 40.f, 120.f);
	m_fFov = m_fDefaultFov;
	m_fTargetFov = m_fDefaultFov;
	m_fMouseDeltaX = 0.f;
	m_fMouseDeltaY = 0.f;
	m_bShowHelp = false;
	m_bSmoothMode = false;
	m_bHudHidden = false;
	m_bPausedByCam = false;
	m_bSavedPauseString = bShowPauseString;
	m_SavedHudFlags.assign(psHUD_Flags);
	m_fToastTimer = 0.f;
	m_szToast[0] = 0;

	_unlink(name);
	file = FS.w_open(name);
	if (file)
	{
		g_position.set_position = false;
		IR_Capture(); // capture input
		m_Camera.invert(Device.mView);
		m_fCameraBoundary = 100.f;

		// parse yaw
		Fvector& dir = m_Camera.k;
		Fvector DYaw;
		DYaw.set(dir.x, 0.f, dir.z);
		DYaw.normalize_safe();
		if (DYaw.x < 0) m_HPB.x = acosf(clampr(DYaw.z, -1.f, 1.f));
		else m_HPB.x = 2 * PI - acosf(clampr(DYaw.z, -1.f, 1.f));

		// parse pitch
		dir.normalize_safe();
		m_HPB.y = asinf(clampr(dir.y, -1.f, 1.f));
		m_HPB.z = 0;

		if (return_ctrl_inputs)
		{
			m_Actor_Position.set(m_Camera.c.x, m_Camera.c.y, m_Camera.c.z);
			float distanceInFrontOfActor = 3.0f;
			Fvector cameraOffset = m_Camera.k;
			cameraOffset.mul(-distanceInFrontOfActor);
			m_Camera.c.add(m_Actor_Position, cameraOffset);
			m_Position.set(m_Camera.c);
		}
		else
		{
			m_Position.set(m_Camera.c);
			m_Actor_Position.set(m_Camera.c.x, m_Camera.c.y, m_Camera.c.z);
		}
		m_fGroundPosition = m_Actor_Position.y - 1.0f;
		m_vVelocity.set(0, 0, 0);
		m_vAngularVelocity.set(0, 0, 0);
		iCount = 0;

		m_vT.set(0, 0, 0);
		m_vR.set(0, 0, 0);
		m_bMakeCubeMap = FALSE;
		m_bMakeScreenshot = FALSE;
		m_bMakeLevelMap = FALSE;
		this->return_ctrl_inputs = return_ctrl_inputs;
		m_CameraBoundaryEnabled = FALSE;
		m_fSpeed0 = pSettings->r_float("demo_record", "speed0");
		m_fSpeed1 = pSettings->r_float("demo_record", "speed1");
		m_fSpeed2 = pSettings->r_float("demo_record", "speed2");
		m_fSpeed3 = pSettings->r_float("demo_record", "speed3");
		m_fAngSpeed0 = pSettings->r_float("demo_record", "ang_speed0");
		m_fAngSpeed1 = pSettings->r_float("demo_record", "ang_speed1");
		m_fAngSpeed2 = pSettings->r_float("demo_record", "ang_speed2");
		m_fAngSpeed3 = pSettings->r_float("demo_record", "ang_speed3");

		Device.seqRender.Add(this, REG_PRIORITY_LOW);
		SetToast("Debug Cam | WASD+EQ/Space/Ctrl | Wheel: Speed (%.1f m/s) | F1: Help | Enter: Teleport", m_fFlySpeed);
	}
	else
	{
		fLifeTime = -1;
	}
}

CDemoRecord::CDemoRecord(const char* name, xr_unordered_set<CDemoRecord*>* pDemoRecords, BOOL isInputBlocked, float life_time, BOOL return_ctrl_inputs) : CDemoRecord(name, life_time, return_ctrl_inputs)
{
	pDemoRecords->insert(this);
	this->pDemoRecords = pDemoRecords;
	this->isInputBlocked = isInputBlocked;
	this->return_ctrl_inputs = return_ctrl_inputs;
	if (!file)
	{
		StopDemo();
	}
	// when demo_record is launched, mouse controls are redirected to camera movements, so we hide the cursor
	GetUICursor().Hide();
}

void CDemoRecord::StopDemo()
{
	fLifeTime = -1;
	if (pDemoRecords)
	{
		pDemoRecords->erase(this);
	}
}

void CDemoRecord::EnableReturnCtrlInputs()
{
	return_ctrl_inputs = TRUE;
}

void CDemoRecord::SetCameraBoundary(float boundary)
{
	m_CameraBoundaryEnabled = TRUE;
	m_fCameraBoundary = boundary;
}

CDemoRecord::~CDemoRecord()
{
	if (m_bHudHidden)
	{
		psHUD_Flags.assign(m_SavedHudFlags);
		m_bHudHidden = false;
	}
	if (m_bPausedByCam)
	{
		if (Device.Paused())
			Device.Pause(FALSE, TRUE, TRUE, "demo_record");
		bShowPauseString = m_bSavedPauseString;
		m_bPausedByCam = false;
	}
	if (file)
	{
		IR_Release(); // release input
		FS.w_close(file);
	}
	if (pDemoRecords)
	{
		pDemoRecords->erase(this);
	}
	g_bDisableRedText = stored_red_text;

	Device.seqRender.Remove(this);
}

// +X, -X, +Y, -Y, +Z, -Z
static Fvector cmNorm[6] = {
	{0.f, 1.f, 0.f}, {0.f, 1.f, 0.f}, {0.f, 0.f, -1.f}, {0.f, 0.f, 1.f}, {0.f, 1.f, 0.f}, {0.f, 1.f, 0.f}
};
static Fvector cmDir[6] = {
	{1.f, 0.f, 0.f}, {-1.f, 0.f, 0.f}, {0.f, 1.f, 0.f}, {0.f, -1.f, 0.f}, {0.f, 0.f, 1.f}, {0.f, 0.f, -1.f}
};


void CDemoRecord::MakeScreenshotFace()
{
	switch (m_Stage)
	{
	case 0:
		s_hud_flag.assign(psHUD_Flags);
		psHUD_Flags.assign(0);
		break;
	case 1:
		Render->Screenshot();
		psHUD_Flags.assign(s_hud_flag);
		m_bMakeScreenshot = FALSE;
		break;
	}
	m_Stage++;
}


void GetLM_BBox(Fbox& bb, INT Step)
{
	float half_x = bb.min.x + (bb.max.x - bb.min.x) / 2;
	float half_z = bb.min.z + (bb.max.z - bb.min.z) / 2;
	switch (Step)
	{
	case 0:
		bb.max.x = half_x;
		bb.min.z = half_z;
		break;
	case 1:
		bb.min.x = half_x;
		bb.min.z = half_z;
		break;
	case 2:
		bb.max.x = half_x;
		bb.max.z = half_z;
		break;
	case 3:
		bb.min.x = half_x;
		bb.max.z = half_z;
		break;
	default:
		break;
	}
}

void CDemoRecord::MakeLevelMapProcess()
{
	switch (m_Stage)
	{
	case 0:
		{
			s_dev_flags = psDeviceFlags;
			s_hud_flag.assign(psHUD_Flags);
			psDeviceFlags.zero();
			psDeviceFlags.set(rsClearBB | rsDrawStatic, TRUE);
		}
		break;

	case DEVICE_RESET_PRECACHE_FRAME_COUNT + 30:
		{
			setup_lm_screenshot_matrices();

			string_path tmp;
			if (m_iLMScreenshotFragment == -1)
				xr_sprintf(tmp, sizeof(tmp), "map_%s", *g_pGameLevel->name());
			else
				xr_sprintf(tmp, sizeof(tmp), "map_%s#%d", *g_pGameLevel->name(), m_iLMScreenshotFragment);

			if (m_iLMScreenshotFragment != -1)
			{
				++m_iLMScreenshotFragment;

				if (m_iLMScreenshotFragment != 4)
				{
					curr_lm_fbox = get_level_screenshot_bound();
					GetLM_BBox(curr_lm_fbox, m_iLMScreenshotFragment);
					m_Stage -= 20;
				}
			}

			Render->Screenshot(IRender_interface::SM_FOR_LEVELMAP, tmp);

			if (m_iLMScreenshotFragment == -1 || m_iLMScreenshotFragment == 4)
			{
				psHUD_Flags.assign(s_hud_flag);
				psDeviceFlags = s_dev_flags;
				m_bMakeLevelMap = FALSE;
				m_iLMScreenshotFragment = -1;
			}
		}
		break;
	default:
		{
			setup_lm_screenshot_matrices();
		}
		break;
	}
	m_Stage++;
}

void CDemoRecord::MakeCubeMapFace(Fvector& D, Fvector& N)
{
	string32 buf;
	switch (m_Stage)
	{
	case 0:
		N.set(cmNorm[m_Stage]);
		D.set(cmDir[m_Stage]);
		s_hud_flag.assign(psHUD_Flags);
		psHUD_Flags.assign(0);
		break;
	case 1:
	case 2:
	case 3:
	case 4:
	case 5:
		N.set(cmNorm[m_Stage]);
		D.set(cmDir[m_Stage]);
		Render->Screenshot(IRender_interface::SM_FOR_CUBEMAP, itoa(m_Stage, buf, 10));
		break;
	case 6:
		Render->Screenshot(IRender_interface::SM_FOR_CUBEMAP, itoa(m_Stage, buf, 10));
		N.set(m_Camera.j);
		D.set(m_Camera.k);
		psHUD_Flags.assign(s_hud_flag);
		m_bMakeCubeMap = FALSE;
		break;
	}
	m_Stage++;
}

BOOL CDemoRecord::ProcessCam(SCamEffectorInfo& info)
{
	info.dont_apply = false;
	if (0 == file) return TRUE;

	// Real wall-clock dt so the debug camera flies smoothly at full FPS even while the world is paused!
	const float nowReal = m_RealTimer.GetElapsed_sec();
	const float dt = clampr(nowReal - m_fLastRealTime, 0.0001f, 0.05f);
	m_fLastRealTime = nowReal;

	if (m_fToastTimer > 0.f)
		m_fToastTimer = _max(0.f, m_fToastTimer - dt);

	m_Starting_Position.set(m_Position.x, m_Position.y, m_Position.z);

	if (m_bMakeScreenshot)
	{
		MakeScreenshotFace();
		info.n.set(m_Camera.j);
		info.d.set(m_Camera.k);
		info.p.set(m_Camera.c);
		info.fFov = m_fFov;
	}
	else if (m_bMakeLevelMap)
	{
		MakeLevelMapProcess();
		info.dont_apply = true;
	}
	else if (m_bMakeCubeMap)
	{
		MakeCubeMapFace(info.d, info.n);
		info.p.set(m_Camera.c);
		info.fAspect = 1.f;
	}
	else
	{
		const bool acceptControls = !isInputBlocked && !m_b_redirect_input_to_level &&
			(!Console || !Console->bVisible) && !Device.imgui_shown();

		// --------------------------------------------------------------------
		// 1. Crisp 1:1 UE5-style Mouse Look + Optional Roll & Live FOV
		// --------------------------------------------------------------------
		float yawDelta = 0.f;
		float pitchDelta = 0.f;
		float rollDelta = 0.f;

		if (acceptControls)
		{
			// Scale mouse sensitivity subtly with FOV when zoomed in (just like FPS optics)
			const float fovSensScale = clampr(m_fFov / _max(m_fDefaultFov, 1.f), 0.25f, 1.25f);
			yawDelta = m_fMouseDeltaX * fovSensScale;
			pitchDelta = m_fMouseDeltaY * fovSensScale;

			const float rollSpeed = 1.35f; // rad/sec
			if (IR_GetKeyState(DIK_LBRACKET) || IR_GetKeyState(DIK_NUMPAD7))
				rollDelta += rollSpeed * dt;
			if (IR_GetKeyState(DIK_RBRACKET) || IR_GetKeyState(DIK_NUMPAD9))
				rollDelta -= rollSpeed * dt;

			// Live FOV zoom: Z / = / Numpad+ zooms in, X / - / Numpad- zooms out
			const float fovRate = 45.f * dt;
			if (IR_GetKeyState(DIK_Z) || IR_GetKeyState(DIK_EQUALS) || IR_GetKeyState(DIK_ADD))
				m_fTargetFov = clampr(m_fTargetFov - fovRate, 15.f, 120.f);
			if (IR_GetKeyState(DIK_X) || IR_GetKeyState(DIK_MINUS) || IR_GetKeyState(DIK_SUBTRACT))
				m_fTargetFov = clampr(m_fTargetFov + fovRate, 15.f, 120.f);
		}
		m_fMouseDeltaX = 0.f;
		m_fMouseDeltaY = 0.f;

		if (m_bSmoothMode)
		{
			// Buttery cinematic look smoothing (exponential decay, framerate-independent)
			const float rotRate = 1.f - expf(-dt * 12.f);
			Fvector targetAng = { pitchDelta / dt, yawDelta / dt, rollDelta / dt };
			m_vAngularVelocity.lerp(m_vAngularVelocity, targetAng, rotRate);
			m_HPB.x -= m_vAngularVelocity.y * dt;
			m_HPB.y -= m_vAngularVelocity.x * dt;
			m_HPB.z += m_vAngularVelocity.z * dt;
		}
		else
		{
			// Instant zero-lag 1:1 viewport look
			m_vAngularVelocity.set(0.f, 0.f, 0.f);
			m_HPB.x -= yawDelta;
			m_HPB.y -= pitchDelta;
			m_HPB.z += rollDelta;
		}

		// Clamp pitch to [-89 deg, +89 deg] to prevent gimbal flip; wrap yaw cleanly
		const float maxPitch = PI_DIV_2 - 0.017f;
		clamp(m_HPB.y, -maxPitch, maxPitch);
		while (m_HPB.x < 0.f) m_HPB.x += PI_MUL_2;
		while (m_HPB.x >= PI_MUL_2) m_HPB.x -= PI_MUL_2;

		const float fovAlpha = 1.f - expf(-dt * 14.f);
		m_fFov = m_fFov + (m_fTargetFov - m_fFov) * fovAlpha;

		if (g_position.set_position)
		{
			m_Position.set(g_position.p);
			g_position.set_position = false;
		}
		else
		{
			g_position.p.set(m_Position);
		}

		if (g_direction.set_direction)
		{
			m_HPB.set(g_direction.d);
			g_direction.set_direction = false;
		}
		else
		{
			g_direction.d.set(m_HPB);
		}

		// Build orientation before translating so WASD uses the exact current frame's aim direction
		m_Camera.setHPB(m_HPB.x, m_HPB.y, m_HPB.z);

		// --------------------------------------------------------------------
		// 2. UE5 Viewport Flight Controls:
		//    WASD (or Arrows) = Fly Forward/Back + Strafe Left/Right
		//    E / Space        = World Up (+Y)
		//    Q / C / LCtrl    = World Down (-Y)
		//    LShift           = 3.5x Sprint Boost
		//    LAlt             = 0.20x Precision Slow
		//    Mouse Wheel      = Live Fly Speed (0.25 .. 300 m/s)
		// --------------------------------------------------------------------
		Fvector wishWorld = { 0.f, 0.f, 0.f };
		float speedMult = 1.f;

		if (acceptControls)
		{
			float moveFwd = 0.f;
			float moveRight = 0.f;
			float moveUp = 0.f;

			if (IR_GetKeyState(DIK_W) || IR_GetKeyState(DIK_UP)) moveFwd += 1.f;
			if (IR_GetKeyState(DIK_S) || IR_GetKeyState(DIK_DOWN)) moveFwd -= 1.f;
			if (IR_GetKeyState(DIK_D) || IR_GetKeyState(DIK_RIGHT)) moveRight += 1.f;
			if (IR_GetKeyState(DIK_A) || IR_GetKeyState(DIK_LEFT)) moveRight -= 1.f;
			if (IR_GetKeyState(DIK_E) || IR_GetKeyState(DIK_SPACE)) moveUp += 1.f;
			if (IR_GetKeyState(DIK_Q) || IR_GetKeyState(DIK_C) || IR_GetKeyState(DIK_LCONTROL)) moveUp -= 1.f;

			if (IR_GetKeyState(DIK_LSHIFT))
				speedMult = 3.5f;
			else if (IR_GetKeyState(DIK_LMENU))
				speedMult = 0.20f;

			Fvector fwdDir = m_Camera.k;
			fwdDir.normalize_safe();
			Fvector rightDir = m_Camera.i;
			rightDir.normalize_safe();

			wishWorld.mad(fwdDir, moveFwd);
			wishWorld.mad(rightDir, moveRight);
			wishWorld.y += moveUp;

			const float wishLen = wishWorld.magnitude();
			if (wishLen > 1.f)
				wishWorld.div(wishLen);
		}

		const float activeSpeed = m_fFlySpeed * speedMult;
		Fvector targetVel;
		targetVel.mul(wishWorld, activeSpeed);

		// Framerate-independent exponential damping (snappy UE5 viewport vs buttery cinematic mode)
		const float velResponsiveness = m_bSmoothMode ? 4.5f : 24.f;
		const float velAlpha = 1.f - expf(-dt * velResponsiveness);
		m_vVelocity.lerp(m_vVelocity, targetVel, velAlpha);
		if (m_vVelocity.square_magnitude() < 1e-6f && targetVel.square_magnitude() == 0.f)
			m_vVelocity.set(0.f, 0.f, 0.f);

		m_Position.mad(m_vVelocity, dt);

		if (m_CameraBoundaryEnabled)
		{
			float x = m_Position.x;
			float y = m_Position.y;
			float z = m_Position.z;
			if (_abs(m_Position.x - m_Actor_Position.x) > m_fCameraBoundary) x = m_Starting_Position.x;
			if (_abs(m_Position.y - m_Actor_Position.y) > m_fCameraBoundary) y = m_Starting_Position.y;
			if (_abs(m_Position.z - m_Actor_Position.z) > m_fCameraBoundary) z = m_Starting_Position.z;
			if (m_Position.y < m_fGroundPosition) y = m_Starting_Position.y;
			m_Position.set(x, y, z);
		}

		m_Camera.translate_over(m_Position);

		// Apply camera transform & live FOV
		info.n.set(m_Camera.j);
		info.d.set(m_Camera.k);
		info.p.set(m_Camera.c);
		info.fFov = m_fFov;

		fLifeTime -= dt;
		if (fLifeTime < 0)
		{
			StopDemo();
		}

		m_vT.set(0, 0, 0);
		m_vR.set(0, 0, 0);
	}
	return TRUE;
}

extern int mouse_button_2_key[];

void CDemoRecord::IR_OnMousePress(int btn)
{
	if (m_b_redirect_input_to_level)
	{
		g_pGameLevel->IR_OnMousePress(btn);
		return;
	}
	// Middle mouse button resets FOV & camera roll cleanly
	if (!isInputBlocked && (!Console || !Console->bVisible) && !Device.imgui_shown() && btn == 2)
	{
		m_fTargetFov = m_fDefaultFov;
		m_HPB.z = 0.f;
		SetToast("Reset FOV (%.0f) & Roll", m_fDefaultFov);
		return;
	}
	IR_OnKeyboardPress(mouse_button_2_key[btn]);
}

void CDemoRecord::IR_OnMouseRelease(int btn)
{
	if (m_b_redirect_input_to_level)
	{
		g_pGameLevel->IR_OnMouseRelease(btn);
		return;
	}
	IR_OnKeyboardRelease(mouse_button_2_key[btn]);
}

void CDemoRecord::IR_OnMouseWheel(int direction)
{
	if (isInputBlocked) return;
	if (m_b_redirect_input_to_level)
	{
		g_pGameLevel->IR_OnMouseWheel(direction);
		return;
	}
	if ((Console && Console->bVisible) || Device.imgui_shown())
		return;

	// UE5-style mouse wheel live camera speed scaling (0.25 .. 300 m/s)
	if (direction > 0)
		m_fFlySpeed = clampr(m_fFlySpeed * 1.25f, 0.25f, 300.f);
	else if (direction < 0)
		m_fFlySpeed = clampr(m_fFlySpeed / 1.25f, 0.25f, 300.f);

	SetToast("Fly Speed: %.2f m/s", m_fFlySpeed);
}

void CDemoRecord::IR_OnKeyboardPress(int dik)
{
	if (isInputBlocked)
	{
		if (dik == DIK_PAUSE || dik == DIK_P)
			ToggleWorldPause();
		if (dik == DIK_GRAVE)
			Console->Show();
		if (dik == DIK_ESCAPE)
			Console->Execute("main_menu on");
		return;
	}

	if (dik == DIK_MULTIPLY || dik == DIK_RCONTROL || (dik == DIK_TAB && return_ctrl_inputs))
		m_b_redirect_input_to_level = !m_b_redirect_input_to_level;

	if (m_b_redirect_input_to_level)
	{
		if (return_ctrl_inputs)
			GetUICursor().Show();
		g_pGameLevel->IR_OnKeyboardPress(dik);
		return;
	}
	else
	{
		if (GetUICursor().IsVisible())
			GetUICursor().Hide();

		if (dik == DIK_TAB && return_ctrl_inputs)
		{
			g_pGameLevel->IR_OnKeyboardPress(dik);
			return;
		}
	}

	if (dik == DIK_GRAVE)
	{
		Console->Show();
		return;
	}
	if (dik == DIK_ESCAPE)
	{
		StopDemo();
		if (return_ctrl_inputs)
		{
			GetUICursor().Show();
			g_pGameLevel->IR_OnKeyboardPress(dik);
		}
		return;
	}

	if (Device.imgui_shown())
		return;

	// Enter: Teleport player cleanly upright to current debug camera position and exit
	if (dik == DIK_RETURN || dik == DIK_NUMPADENTER)
	{
		if (!m_CameraBoundaryEnabled || Core.isDebug())
		{
			if (g_pGameLevel && g_pGameLevel->CurrentEntity())
			{
				Fmatrix upright;
				upright.setHPB(m_HPB.x, 0.f, 0.f);
				upright.translate_over(m_Position);
				g_pGameLevel->CurrentEntity()->ForceTransform(upright);
				StopDemo();
			}
		}
		return;
	}

	if (dik == DIK_PAUSE || dik == DIK_P)
	{
		ToggleWorldPause();
		return;
	}

	if (dik == DIK_F1)
	{
		m_bShowHelp = !m_bShowHelp;
		return;
	}

	if (dik == DIK_H)
	{
		ToggleHudHidden();
		return;
	}

	if (dik == DIK_M)
	{
		m_bSmoothMode = !m_bSmoothMode;
		SetToast("Camera Mode: %s", m_bSmoothMode ? "Cinematic Smooth" : "Snappy UE5");
		return;
	}

	if (dik == DIK_R)
	{
		m_fTargetFov = m_fDefaultFov;
		m_HPB.z = 0.f;
		SetToast("Reset FOV (%.0f) & Roll", m_fDefaultFov);
		return;
	}

	// Quick speed presets (1=Walk, 2=Cruise, 3=Fast, 4=Turbo)
	if (dik == DIK_1) { m_fFlySpeed = 2.f;   SetToast("Fly Speed: 2.0 m/s (Walk)"); return; }
	if (dik == DIK_2) { m_fFlySpeed = 10.f;  SetToast("Fly Speed: 10.0 m/s (Cruise)"); return; }
	if (dik == DIK_3) { m_fFlySpeed = 35.f;  SetToast("Fly Speed: 35.0 m/s (Fast)"); return; }
	if (dik == DIK_4) { m_fFlySpeed = 120.f; SetToast("Fly Speed: 120.0 m/s (Turbo)"); return; }

	if (dik == DIK_K) { RecordKey(); SetToast("Recorded Keyframe #%d", iCount); return; }
	if (dik == DIK_BACK) { MakeCubemap(); return; }
	if (dik == DIK_F11) { MakeLevelMapScreenshot(IR_GetKeyState(DIK_LCONTROL)); return; }
	if (dik == DIK_F12) { MakeScreenshot(); return; }
}

void CDemoRecord::IR_OnKeyboardRelease(int dik)
{
	if (isInputBlocked) return;
	if (m_b_redirect_input_to_level)
	{
		g_pGameLevel->IR_OnKeyboardRelease(dik);
	}
	else if (dik == DIK_F12 && return_ctrl_inputs)
	{
		g_pGameLevel->IR_OnKeyboardRelease(dik);
	}
}

void CDemoRecord::IR_OnKeyboardHold(int dik)
{
	if (isInputBlocked) return;
	if (m_b_redirect_input_to_level)
	{
		g_pGameLevel->IR_OnKeyboardHold(dik);
		return;
	}
	// Movement, roll, and FOV zoom are sampled continuously via IR_GetKeyState in ProcessCam
	// so flight remains 100% responsive and framerate-independent even while the world is paused.
}

void CDemoRecord::IR_OnMouseMove(int dx, int dy)
{
	if (isInputBlocked) return;
	if (m_b_redirect_input_to_level)
	{
		g_pGameLevel->IR_OnMouseMove(dx, dy);
		return;
	}
	if ((Console && Console->bVisible) || Device.imgui_shown())
		return;

	if (dx || dy)
	{
		// Exact 1:1 sensitivity parity with CActor::IR_OnMouseMove
		const float sens = _max(psMouseSens * psMouseSensScale, 0.005f) / 50.f;
		m_fMouseDeltaX += float(dx) * sens;
		m_fMouseDeltaY += (psMouseInvert.test(1) ? -1.f : 1.f) * float(dy) * sens * psMouseSensVerticalK * 0.75f;
	}
}

void CDemoRecord::IR_OnMouseHold(int btn)
{
	if (isInputBlocked) return;
	if (m_b_redirect_input_to_level)
	{
		g_pGameLevel->IR_OnMouseHold(btn);
		return;
	}
}

void CDemoRecord::RecordKey()
{
	Fmatrix g_matView;

	g_matView.invert(m_Camera);
	file->w(&g_matView, sizeof(Fmatrix));
	iCount++;
}

void CDemoRecord::MakeCubemap()
{
	m_bMakeCubeMap = TRUE;
	m_Stage = 0;
}

void CDemoRecord::MakeScreenshot()
{
	m_bMakeScreenshot = TRUE;
	m_Stage = 0;
}

void CDemoRecord::MakeLevelMapScreenshot(BOOL bHQ)
{
	if (!bHQ)
		m_iLMScreenshotFragment = -1;
	else
		m_iLMScreenshotFragment = 0;

	curr_lm_fbox = get_level_screenshot_bound();
	GetLM_BBox(curr_lm_fbox, m_iLMScreenshotFragment);

	m_bMakeLevelMap = TRUE;
	m_Stage = 0;
}

void CDemoRecord::OnRender()
{
	if (!pApp || !pApp->pFontSystem)
		return;
	if (m_bMakeScreenshot || m_bMakeCubeMap || m_bMakeLevelMap)
		return;
	if (!m_bShowHelp && m_fToastTimer <= 0.f)
		return;

	CGameFont* F = pApp->pFontSystem;
	F->Clear();
	F->SetAligment(CGameFont::alLeft);
	F->OutSet(18.f, 18.f);

	if (m_bShowHelp)
	{
		F->SetColor(color_rgba(120, 220, 255, 245));
		F->OutNext("DEBUG CAMERA (UE5 Mode)   [F1 Hide]   [ESC Exit]");

		F->SetColor(color_rgba(235, 235, 235, 235));
		F->OutNext("Pos: (%.2f, %.2f, %.2f)   Yaw: %.1f  Pitch: %.1f  Roll: %.1f",
			m_Position.x, m_Position.y, m_Position.z,
			rad2deg(m_HPB.x), rad2deg(m_HPB.y), rad2deg(m_HPB.z));
		F->OutNext("Speed: %.2f m/s   FOV: %.1f   World: %s   Mode: %s   HUD: %s",
			m_fFlySpeed, m_fFov,
			Device.Paused() ? "PAUSED" : "LIVE",
			m_bSmoothMode ? "Smooth" : "Snappy",
			m_bHudHidden ? "OFF" : "ON");

		F->SetColor(color_rgba(195, 205, 215, 220));
		F->OutNext("  WASD / Arrows      : Fly Forward / Back / Strafe");
		F->OutNext("  E / Space          : Fly Up   |   Q / C / LCtrl : Fly Down");
		F->OutNext("  Mouse Wheel        : Adjust Fly Speed  (1/2/3/4 Presets)");
		F->OutNext("  LShift / LAlt      : 3.5x Sprint  /  0.2x Precision Crawl");
		F->OutNext("  Z / X  or  + / -   : Zoom FOV In / Out   |  [ / ] : Roll   |  R / MMB : Reset");
		F->OutNext("  Enter              : Teleport Player Here & Exit");
		F->OutNext("  P / Pause          : Freeze / Unfreeze World (free-fly while paused)");
		F->OutNext("  H                  : Hide / Show HUD   |   M : Toggle Smooth Inertia");
		F->OutNext("  F12 : Screenshot   |   K : Record Key (%d)   |   F11 : Level Map", iCount);
	}
	else if (m_fToastTimer > 0.f && m_szToast[0])
	{
		const u8 alpha = u8(clampr(m_fToastTimer * 2.f, 0.f, 1.f) * 235.f);
		F->SetColor(color_rgba(170, 230, 255, alpha));
		F->OutNext("%s", m_szToast);
	}

	F->OnRender();
}
