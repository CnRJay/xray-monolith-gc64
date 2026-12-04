#include "stdafx.h"
#include "UIXmlInit.h"
#include "../level.h"
#include "../string_table.h"
#include "UIFrameWindow.h"
#include "UICheckButton.h"
#include "UICustomSpin.h"
#include "UIRadioButton.h"
#include "UIProgressBar.h"
#include "UIProgressShape.h"
#include "UITabControl.h"
//#include "UILabel.h"
#include "UIAnimatedStatic.h"
#include "uixmlinit.h"
#include "UIListBox.h"
#include "UIComboBox.h"
#include "UITrackBar.h"
#include "game_base_space.h"

#include "UITextureMaster.h"
#include "UIDragDropListEx.h"
#include "UIDragDropReferenceList.h"
#include "UItabButtonMP.h"
#include "UITabScrollArrows.h"
#include "UILines.h"
#include "UI3dStatic.h"

extern int keyname_to_dik(LPCSTR);

#define ARIAL_FONT_NAME			"arial"

#define MEDIUM_FONT_NAME		"medium"
#define SMALL_FONT_NAME			"small"

#define GRAFFITI19_FONT_NAME	"graffiti19"
#define GRAFFITI22_FONT_NAME	"graffiti22"
#define GRAFFITI32_FONT_NAME	"graffiti32"
#define GRAFFITI50_FONT_NAME	"graffiti50"

#define LETTERICA16_FONT_NAME	"letterica16"
#define LETTERICA18_FONT_NAME	"letterica18"
#define LETTERICA25_FONT_NAME	"letterica25"

#define DI_FONT_NAME			"di"

//////////////////////////////////////////////////////////////////////////

const char* const COLOR_DEFINITIONS = "color_defs.xml";
CUIXmlInit::ColorDefs* CUIXmlInit::m_pColorDefs = NULL;

namespace
{
	u32 GetColorNode(CUIXml& xml_doc, XML_NODE* node, u32 def_clr)
	{
		if (!node)
			return color_argb(0xff, def_clr, def_clr, def_clr);

		LPCSTR clr_def = xml_doc.ReadAttrib(node, "color", NULL);
		if (clr_def)
		{
			const auto* defs = CUIXmlInit::GetColorDefs();
			auto it = defs->find(clr_def);
			VERIFY(it != defs->end());
			return (it != defs->end()) ? it->second : color_argb(0xff, def_clr, def_clr, def_clr);
		}
		int r = xml_doc.ReadAttribInt(node, "r", def_clr);
		int g = xml_doc.ReadAttribInt(node, "g", def_clr);
		int b = xml_doc.ReadAttribInt(node, "b", def_clr);
		int a = xml_doc.ReadAttribInt(node, "a", 0xff);
		return color_argb(a, r, g, b);
	}

	bool InitAlignmentNode(CUIXml& xml_doc, XML_NODE* node, float& x, float& y, CUIWindow* pWnd)
	{
		if (!node)
			return false;

		LPCSTR wnd_alignment = xml_doc.ReadAttrib(node, "alignment", "");
		if (wnd_alignment && strchr(wnd_alignment, 'c'))
			pWnd->SetAlignment(waCenter);

		LPCSTR alignStr = xml_doc.ReadAttrib(node, "align", "");
		bool result = false;
		if (alignStr && alignStr[0] != 0)
		{
			if (strchr(alignStr, 'r')) { x = CUIXmlInit::ApplyAlignX(x, alRight); result = true; }
			if (strchr(alignStr, 'b')) { y = CUIXmlInit::ApplyAlignY(y, alBottom); result = true; }
			if (strchr(alignStr, 'c')) { CUIXmlInit::ApplyAlign(x, y, alCenter); result = true; }
		}
		return result;
	}

	bool InitFontNode(CUIXml& xml_doc, XML_NODE* node, u32& color, CGameFont*& pFnt)
	{
		color = GetColorNode(xml_doc, node, 0xff);
		LPCSTR font_name = node ? xml_doc.ReadAttrib(node, "font", NULL) : NULL;
		if (!font_name)
		{
			pFnt = NULL;
			return false;
		}
		if (!xr_strcmp(font_name, GRAFFITI19_FONT_NAME)) pFnt = UI().Font().pFontGraffiti19Russian;
		else if (!xr_strcmp(font_name, GRAFFITI22_FONT_NAME)) pFnt = UI().Font().pFontGraffiti22Russian;
		else if (!xr_strcmp(font_name, GRAFFITI32_FONT_NAME)) pFnt = UI().Font().pFontGraffiti32Russian;
		else if (!xr_strcmp(font_name, GRAFFITI50_FONT_NAME)) pFnt = UI().Font().pFontGraffiti50Russian;
		else if (!xr_strcmp(font_name, "arial_14")) pFnt = UI().Font().pFontArial14;
		else if (!xr_strcmp(font_name, MEDIUM_FONT_NAME)) pFnt = UI().Font().pFontMedium;
		else if (!xr_strcmp(font_name, SMALL_FONT_NAME)) pFnt = UI().Font().pFontStat;
		else if (!xr_strcmp(font_name, LETTERICA16_FONT_NAME)) pFnt = UI().Font().pFontLetterica16Russian;
		else if (!xr_strcmp(font_name, LETTERICA18_FONT_NAME)) pFnt = UI().Font().pFontLetterica18Russian;
		else if (!xr_strcmp(font_name, LETTERICA25_FONT_NAME)) pFnt = UI().Font().pFontLetterica25;
		else if (!xr_strcmp(font_name, DI_FONT_NAME)) pFnt = UI().Font().pFontDI;
		else { R_ASSERT3(0, "unknown font", font_name); pFnt = NULL; }
		return true;
	}

	bool InitTextNode(CUIXml& xml_doc, XML_NODE* text_node, CUILines* pLines)
	{
		if (!text_node)
			return false;

		u32 color;
		CGameFont* pTmpFont = NULL;
		InitFontNode(xml_doc, text_node, color, pTmpFont);
		pLines->SetTextColor(color);
		R_ASSERT(pTmpFont);
		pLines->SetFont(pTmpFont);

		LPCSTR al = xml_doc.ReadAttrib(text_node, "align", "");
		if (al && al[0] != 0)
		{
			if (0 == xr_strcmp(al, "c")) pLines->SetTextAlignment(CGameFont::alCenter);
			else if (0 == xr_strcmp(al, "r")) pLines->SetTextAlignment(CGameFont::alRight);
			else if (0 == xr_strcmp(al, "l")) pLines->SetTextAlignment(CGameFont::alLeft);
		}

		LPCSTR val = xml_doc.ReadAttrib(text_node, "vert_align", "");
		if (val && val[0] != 0)
		{
			if (0 == xr_strcmp(val, "c")) pLines->SetVTextAlignment(valCenter);
			else if (0 == xr_strcmp(val, "b")) pLines->SetVTextAlignment(valBotton);
			else if (0 == xr_strcmp(val, "t")) pLines->SetVTextAlignment(valTop);
		}

		pLines->SetTextComplexMode(xml_doc.ReadAttribInt(text_node, "complex_mode", 0) ? true : false);

		float text_x = xml_doc.ReadAttribFlt(text_node, "x", 0.0f);
		float text_y = xml_doc.ReadAttribFlt(text_node, "y", 0.0f);
		pLines->m_TextOffset.set(text_x, text_y);

		LPCSTR text = xml_doc.Read(text_node, NULL);
		if (text && text[0] != 0)
			pLines->SetText(CStringTable().translate(text).c_str());

		return true;
	}

	bool InitTextureNode(CUIXml& xml_doc, XML_NODE* parent_node, ITextureOwner* pWnd)
	{
		XML_NODE* tex_node = parent_node ? parent_node->FirstChild("texture") : NULL;
		LPCSTR texture = NULL;
		LPCSTR shader = NULL;
		if (tex_node)
		{
			texture = xml_doc.Read(tex_node, NULL);
			shader = xml_doc.ReadAttrib(tex_node, "shader", NULL);
		}
		if (texture)
		{
			if (shader)
				pWnd->InitTextureEx(texture, shader);
			else
				pWnd->InitTexture(texture);
		}

		Frect rect = { 0.0f, 0.0f, 0.0f, 0.0f };
		if (tex_node)
		{
			rect.x1 = xml_doc.ReadAttribFlt(tex_node, "x", 0.0f);
			rect.y1 = xml_doc.ReadAttribFlt(tex_node, "y", 0.0f);
			rect.x2 = rect.x1 + xml_doc.ReadAttribFlt(tex_node, "width", 0.0f);
			rect.y2 = rect.y1 + xml_doc.ReadAttribFlt(tex_node, "height", 0.0f);
		}

		bool stretch_flag = (parent_node && xml_doc.ReadAttribInt(parent_node, "stretch", 0)) ? true : false;
		pWnd->SetStretchTexture(stretch_flag);

		u32 color = GetColorNode(xml_doc, tex_node, 0xff);
		pWnd->SetTextureColor(color);

		if (rect.width() != 0 && rect.height() != 0)
			pWnd->SetTextureRect(rect);

		return true;
	}

	void InitTextureOffsetNode(CUIXml& xml_doc, XML_NODE* parent_node, CUIStatic* pWnd)
	{
		XML_NODE* off_node = parent_node ? parent_node->FirstChild("texture_offset") : NULL;
		if (off_node)
		{
			float x = xml_doc.ReadAttribFlt(off_node, "x", 0.0f);
			float y = xml_doc.ReadAttribFlt(off_node, "y", 0.0f);
			pWnd->SetTextureOffset(x, y);
		}
		else
		{
			pWnd->SetTextureOffset(0.0f, 0.0f);
		}
	}

	void InitAutoStaticGroupNode(CUIXml& xml_doc, XML_NODE* curr_root, CUIWindow* pParentWnd)
	{
		if (!curr_root)
			curr_root = xml_doc.GetRoot();
		if (!curr_root)
			return;

		XML_NODE* child = curr_root->FirstChild();
		if (!child)
			return;

		XML_NODE* _stored_root = xml_doc.GetLocalRoot();
		bool root_switched = false;
		int cnt_static = 0;
		int cnt_frameline = 0;
		int cnt_framewindow = 0;
		string512 buff;

		for (XML_NODE* node = child; node; node = node->NextSibling())
		{
			LPCSTR node_name = node->Value();
			if (!node_name || (node_name[0] != 'a' && node_name[0] != 'A'))
				continue;

			if (0 == stricmp(node_name, "auto_static"))
			{
				if (!root_switched) { xml_doc.SetLocalRoot(curr_root); root_switched = true; }
				CUIStatic* pUIStatic = xr_new<CUIStatic>();
				CUIXmlInit::InitStatic(xml_doc, "auto_static", cnt_static, pUIStatic);
				xr_sprintf(buff, "auto_static_%d", cnt_static);
				pUIStatic->SetWindowName(buff);
				pUIStatic->SetAutoDelete(true);
				pParentWnd->AttachChild(pUIStatic);
				++cnt_static;
			}
			else if (0 == stricmp(node_name, "auto_frameline"))
			{
				if (!root_switched) { xml_doc.SetLocalRoot(curr_root); root_switched = true; }
				CUIFrameLineWnd* pUIFrameline = xr_new<CUIFrameLineWnd>();
				CUIXmlInit::InitFrameLine(xml_doc, "auto_frameline", cnt_frameline, pUIFrameline);
				xr_sprintf(buff, "auto_frameline_%d", cnt_frameline);
				pUIFrameline->SetWindowName(buff);
				pUIFrameline->SetAutoDelete(true);
				pParentWnd->AttachChild(pUIFrameline);
				++cnt_frameline;
			}
			else if (0 == _stricmp(node_name, "auto_framewindow"))
			{
				if (!root_switched) { xml_doc.SetLocalRoot(curr_root); root_switched = true; }
				CUIFrameWindow* pUIFramewindow = xr_new<CUIFrameWindow>();
				CUIXmlInit::InitFrameWindow(xml_doc, "auto_framewindow", cnt_framewindow, pUIFramewindow);
				xr_sprintf(buff, "auto_framewindow_%d", cnt_framewindow);
				pUIFramewindow->SetWindowName(buff);
				pUIFramewindow->SetAutoDelete(true);
				pParentWnd->AttachChild(pUIFramewindow);
				++cnt_framewindow;
			}
		}

		if (root_switched)
			xml_doc.SetLocalRoot(_stored_root);
	}

	void InitWindowNode(CUIXml& xml_doc, XML_NODE* node, CUIWindow* pWnd)
	{
		Fvector2 pos, size;
		pos.x = xml_doc.ReadAttribFlt(node, "x", 0.0f);
		pos.y = xml_doc.ReadAttribFlt(node, "y", 0.0f);
		InitAlignmentNode(xml_doc, node, pos.x, pos.y, pWnd);
		size.x = xml_doc.ReadAttribFlt(node, "width", 0.0f);
		size.y = xml_doc.ReadAttribFlt(node, "height", 0.0f);
		pWnd->SetWndPos(pos);
		pWnd->SetWndSize(size);

		if (XML_NODE* wn = node->FirstChild("window_name"))
			pWnd->SetWindowName(xml_doc.Read(wn, NULL));

		InitAutoStaticGroupNode(xml_doc, node, pWnd);
	}

	void InitStaticNode(CUIXml& xml_doc, XML_NODE* node, CUIStatic* pWnd)
	{
		InitWindowNode(xml_doc, node, pWnd);

		if (XML_NODE* text_node = node->FirstChild("text"))
			InitTextNode(xml_doc, text_node, pWnd->TextItemControl());

		InitTextureNode(xml_doc, node, pWnd);
		InitTextureOffsetNode(xml_doc, node, pWnd);

		bool cover_flag = xml_doc.ReadAttribInt(node, "cover", 0) ? true : false;
		pWnd->SetCoverTexture(cover_flag);

		int flag = xml_doc.ReadAttribInt(node, "heading", 0);
		pWnd->EnableHeading((flag) ? true : false);

		float heading_angle = xml_doc.ReadAttribFlt(node, "heading_angle", 0.0f);
		if (!fis_zero(heading_angle))
		{
			pWnd->EnableHeading(true);
			pWnd->SetConstHeading(true);
			pWnd->SetHeading(deg2rad(heading_angle));
		}

		LPCSTR str_flag = xml_doc.ReadAttrib(node, "light_anim", "");
		if (str_flag && str_flag[0] != 0)
		{
			int flag_cyclic = xml_doc.ReadAttribInt(node, "la_cyclic", 1);
			int flag_text = xml_doc.ReadAttribInt(node, "la_text", 1);
			int flag_texture = xml_doc.ReadAttribInt(node, "la_texture", 1);
			int flag_alpha = xml_doc.ReadAttribInt(node, "la_alpha", 0);

			u8 flags = 0;
			if (flag_cyclic) flags |= LA_CYCLIC;
			if (flag_alpha) flags |= LA_ONLYALPHA;
			if (flag_text) flags |= LA_TEXTCOLOR;
			if (flag_texture) flags |= LA_TEXTURECOLOR;
			pWnd->SetColorAnimation(str_flag, flags);
		}
		else
		{
			pWnd->SetColorAnimation("", LA_CYCLIC | LA_TEXTCOLOR | LA_TEXTURECOLOR);
		}

		str_flag = xml_doc.ReadAttrib(node, "xform_anim", "");
		if (str_flag && str_flag[0] != 0)
		{
			int flag_cyclic = xml_doc.ReadAttribInt(node, "xform_anim_cyclic", 1);
			pWnd->SetXformLightAnim(str_flag, (flag_cyclic) ? true : false);
		}
		else
		{
			pWnd->SetXformLightAnim("", true);
		}

		bool bComplexMode = xml_doc.ReadAttribInt(node, "complex_mode", 0) ? true : false;
		if (bComplexMode)
			pWnd->TextItemControl()->SetTextComplexMode(bComplexMode);

		pWnd->m_stat_hint_text = xml_doc.ReadAttrib(node, "hint", "");
	}
}

//////////////////////////////////////////////////////////////////////////

CUIXmlInit::CUIXmlInit()
{
	InitColorDefs();
}

//////////////////////////////////////////////////////////////////////////

CUIXmlInit::~CUIXmlInit()
{
}

//////////////////////////////////////////////////////////////////////////

Frect CUIXmlInit::GetFRect(CUIXml& xml_doc, LPCSTR path, int index)
{
	R_ASSERT4(xml_doc.NavigateToNode(path,index), "XML node not found", path, xml_doc.m_xml_file_name);
	Frect rect;
	rect.set(0, 0, 0, 0);
	rect.x1 = xml_doc.ReadAttribFlt(path, index, "x");
	rect.y1 = xml_doc.ReadAttribFlt(path, index, "y");
	rect.x2 = rect.x1 + xml_doc.ReadAttribFlt(path, index, "width");
	rect.y2 = rect.y1 + xml_doc.ReadAttribFlt(path, index, "height");

	return rect;
}

bool CUIXmlInit::InitWindow(CUIXml& xml_doc, LPCSTR path,
                            int index, CUIWindow* pWnd)
{
	XML_NODE* node = xml_doc.NavigateToNode(path, index);
	R_ASSERT4(node, "XML node not found", path, xml_doc.m_xml_file_name);
	InitWindowNode(xml_doc, node, pWnd);
	return true;
}

//////////////////////////////////////////////////////////////////////////

bool CUIXmlInit::InitFrameWindow(CUIXml& xml_doc, LPCSTR path,
                                 int index, CUIFrameWindow* pWnd)
{
	R_ASSERT4(xml_doc.NavigateToNode(path,index), "XML node not found", path, xml_doc.m_xml_file_name);

	InitTexture(xml_doc, path, index, pWnd);
	InitWindow(xml_doc, path, index, pWnd);
	return true;
}


bool CUIXmlInit::InitOptionsItem(CUIXml& xml_doc, LPCSTR path, int index, CUIOptionsItem* pWnd)
{
	string256 buf;
	strconcat(sizeof(buf), buf, path, ":options_item");

	if (xml_doc.NavigateToNode(buf, index))
	{
		shared_str entry = xml_doc.ReadAttrib(buf, index, "entry");
		shared_str group = xml_doc.ReadAttrib(buf, index, "group");
		pWnd->AssignProps(entry, group);

		LPCSTR depends = xml_doc.ReadAttrib(buf, index, "depend", NULL);
		if (depends)
		{
			CUIOptionsItem::ESystemDepends d = CUIOptionsItem::sdNothing;

			if (0 == stricmp(depends, "vid"))
				d = CUIOptionsItem::sdVidRestart;
			else if (0 == stricmp(depends, "snd"))
				d = CUIOptionsItem::sdSndRestart;
			else if (0 == stricmp(depends, "restart"))
				d = CUIOptionsItem::sdSystemRestart;
			else if (0 == stricmp(depends, "runtime"))
				d = CUIOptionsItem::sdApplyOnChange;
			else
				Msg("! unknown param [%s] in optionsItem [%s]", depends, entry.c_str());

			pWnd->SetSystemDepends(d);
		}
		return true;
	}
	else return false;
}


bool CUIXmlInit::InitStatic(CUIXml& xml_doc, LPCSTR path,
                            int index, CUIStatic* pWnd)
{
	XML_NODE* node = xml_doc.NavigateToNode(path, index);
	R_ASSERT4(node, "XML node not found", path, xml_doc.m_xml_file_name);
	InitStaticNode(xml_doc, node, pWnd);
	return true;
}

bool CUIXmlInit::Init3dStatic(CUIXml& xml_doc, LPCSTR path,
	int index, CUI3dStatic* pWnd)
{
	R_ASSERT4(xml_doc.NavigateToNode(path, index), "XML node not found", path, xml_doc.m_xml_file_name);

	InitWindow(xml_doc, path, index, pWnd);

	string256 buf;
	InitText(xml_doc, strconcat(sizeof(buf), buf, path, ":text"), index, pWnd);
	InitTexture(xml_doc, path, index, pWnd);
	InitTextureOffset(xml_doc, path, index, pWnd);

	int flag = xml_doc.ReadAttribInt(path, index, "heading", 0);
	pWnd->EnableHeading((flag) ? true : false);

	float heading_angle = xml_doc.ReadAttribFlt(path, index, "heading_angle", 0.0f);
	if (!fis_zero(heading_angle))
	{
		pWnd->EnableHeading(true);
		pWnd->SetConstHeading(true);
		pWnd->SetHeading(deg2rad(heading_angle));
	}

	LPCSTR str_flag = xml_doc.ReadAttrib(path, index, "light_anim", "");
	int flag_cyclic = xml_doc.ReadAttribInt(path, index, "la_cyclic", 1);
	int flag_text = xml_doc.ReadAttribInt(path, index, "la_text", 1);
	int flag_texture = xml_doc.ReadAttribInt(path, index, "la_texture", 1);
	int flag_alpha = xml_doc.ReadAttribInt(path, index, "la_alpha", 0);

	u8 flags = 0;
	if (flag_cyclic) flags |= LA_CYCLIC;
	if (flag_alpha) flags |= LA_ONLYALPHA;
	if (flag_text) flags |= LA_TEXTCOLOR;
	if (flag_texture) flags |= LA_TEXTURECOLOR;

	pWnd->SetColorAnimation(str_flag, flags);

	str_flag = xml_doc.ReadAttrib(path, index, "xform_anim", "");
	flag_cyclic = xml_doc.ReadAttribInt(path, index, "xform_anim_cyclic", 1);

	pWnd->SetXformLightAnim(str_flag, (flag_cyclic) ? true : false);

	bool bComplexMode = xml_doc.ReadAttribInt(path, index, "complex_mode", 0) ? true : false;
	if (bComplexMode)
		pWnd->TextItemControl()->SetTextComplexMode(bComplexMode);

	pWnd->m_stat_hint_text = xml_doc.ReadAttrib(path, index, "hint", "");

	return true;
}

bool CUIXmlInit::InitTextWnd(CUIXml& xml_doc, LPCSTR path, int index, CUITextWnd* pWnd)
{
	XML_NODE* node = xml_doc.NavigateToNode(path, index);
	R_ASSERT4(node, "XML node not found", path, xml_doc.m_xml_file_name);

	InitWindowNode(xml_doc, node, pWnd);

	if (XML_NODE* text_node = node->FirstChild("text"))
		InitTextNode(xml_doc, text_node, &pWnd->TextItemControl());

	LPCSTR str_flag = xml_doc.ReadAttrib(node, "light_anim", "");
	int flag_cyclic = xml_doc.ReadAttribInt(node, "la_cyclic", 1);
	int flag_alpha = xml_doc.ReadAttribInt(node, "la_alpha", 0);

	u8 flags = LA_TEXTCOLOR;
	if (flag_cyclic) flags |= LA_CYCLIC;
	if (flag_alpha) flags |= LA_ONLYALPHA;
	pWnd->SetColorAnimation(str_flag, flags);

	bool bComplexMode = xml_doc.ReadAttribInt(node, "complex_mode", 0) ? true : false;
	if (bComplexMode)
		pWnd->SetTextComplexMode(bComplexMode);

	R_ASSERT3(NULL == node->FirstChild("texture"), xml_doc.m_xml_file_name, path);

	R_ASSERT(pWnd->GetChildNum() == 0);
	return true;
}

bool CUIXmlInit::InitCheck(CUIXml& xml_doc, LPCSTR path, int index, CUICheckButton* pWnd)
{
	InitStatic(xml_doc, path, index, pWnd);

	string256 buf;
	strconcat(sizeof(buf), buf, path, ":texture");
	LPCSTR texture = xml_doc.Read(buf, index, "ui_checker");

	pWnd->InitCheckButton(pWnd->GetWndPos(), pWnd->GetWndSize(), texture);

	u32 color;
	strconcat(sizeof(buf), buf, path, ":text_color:e");
	if (xml_doc.NavigateToNode(buf, index))
	{
		color = GetColor(xml_doc, buf, index, 0x00);
		pWnd->SetStateTextColor(color, S_Enabled);
	}

	strconcat(sizeof(buf), buf, path, ":text_color:d");
	if (xml_doc.NavigateToNode(buf, index))
	{
		color = GetColor(xml_doc, buf, index, 0x00);
		pWnd->SetStateTextColor(color, S_Disabled);
	}

	strconcat(sizeof(buf), buf, path, ":text_color:t");
	if (xml_doc.NavigateToNode(buf, index))
	{
		color = GetColor(xml_doc, buf, index, 0x00);
		pWnd->SetStateTextColor(color, S_Touched);
	}

	strconcat(sizeof(buf), buf, path, ":text_color:h");
	if (xml_doc.NavigateToNode(buf, index))
	{
		color = GetColor(xml_doc, buf, index, 0x00);
		pWnd->SetStateTextColor(color, S_Highlighted);
	}

	InitOptionsItem(xml_doc, path, index, pWnd);

	return true;
}

bool CUIXmlInit::InitSpin(CUIXml& xml_doc, LPCSTR path, int index, CUICustomSpin* pWnd)
{
	InitWindow(xml_doc, path, index, pWnd);
	InitOptionsItem(xml_doc, path, index, pWnd);
	pWnd->InitSpin(pWnd->GetWndPos(), pWnd->GetWndSize());

	string256 foo;
	u32 color;
	strconcat(sizeof(foo), foo, path, ":text_color:e");
	if (xml_doc.NavigateToNode(foo, index))
	{
		color = GetColor(xml_doc, foo, index, 0x00);
		pWnd->SetTextColor(color);
	}
	strconcat(sizeof(foo), foo, path, ":text_color:d");
	if (xml_doc.NavigateToNode(foo, index))
	{
		color = GetColor(xml_doc, foo, index, 0x00);
		pWnd->SetTextColorD(color);
	}

	return true;
}

bool CUIXmlInit::InitText(CUIXml& xml_doc, LPCSTR path, int index, CUIStatic* pWnd)
{
	if (!xml_doc.NavigateToNode(path, index))
		return false;

	return InitText(xml_doc, path, index, pWnd->TextItemControl());
}


bool CUIXmlInit::InitText(CUIXml& xml_doc, LPCSTR path, int index, CUILines* pLines)
{
	if (!xml_doc.NavigateToNode(path, index))
		return false;

	u32 color;
	CGameFont* pTmpFont = NULL;
	InitFont(xml_doc, path, index, color, pTmpFont);
	pLines->SetTextColor(color);
	R_ASSERT(pTmpFont);
	pLines->SetFont(pTmpFont);

	// Load font alignment
	shared_str al = xml_doc.ReadAttrib(path, index, "align");
	if (0 == xr_strcmp(al, "c"))
		pLines->SetTextAlignment(CGameFont::alCenter);
	else if (0 == xr_strcmp(al, "r"))
		pLines->SetTextAlignment(CGameFont::alRight);
	else if (0 == xr_strcmp(al, "l"))
		pLines->SetTextAlignment(CGameFont::alLeft);

	al = xml_doc.ReadAttrib(path, index, "vert_align", "");

	if (0 == xr_strcmp(al, "c"))
		pLines->SetVTextAlignment(valCenter);
	else if (0 == xr_strcmp(al, "b"))
		pLines->SetVTextAlignment(valBotton);
	else if (0 == xr_strcmp(al, "t"))
		pLines->SetVTextAlignment(valTop);

	pLines->SetTextComplexMode(xml_doc.ReadAttribInt(path, index, "complex_mode", 0) ? true : false);

	// Text coordinates
	float text_x = xml_doc.ReadAttribFlt(path, index, "x", 0);
	float text_y = xml_doc.ReadAttribFlt(path, index, "y", 0);

	pLines->m_TextOffset.set(text_x, text_y);

	shared_str text = xml_doc.Read(path, index, NULL);
	if (text.size())
		pLines->SetText(CStringTable().translate(text).c_str());

	return true;
}

////////////////////////////////////////////////////////////////////////////////////////////
extern int keyname_to_dik(LPCSTR);

bool CUIXmlInit::Init3tButton(CUIXml& xml_doc, LPCSTR path, int index, CUI3tButton* pWnd)
{
	R_ASSERT4(xml_doc.NavigateToNode(path,index), "XML node not found", path, xml_doc.m_xml_file_name);

	pWnd->m_frameline_mode = (CUI3tButton::EFrameMode)xml_doc.ReadAttribInt(path, index, "frame_mode", 0);

	pWnd->vertical = (xml_doc.ReadAttribInt(path, index, "vertical", 0) == 1) ? true : false;

	InitWindow(xml_doc, path, index, pWnd);
	pWnd->InitButton(pWnd->GetWndPos(), pWnd->GetWndSize());

	string256 buf;
	InitText(xml_doc, strconcat(sizeof(buf), buf, path, ":text"), index, pWnd);
	u32 color;

	strconcat(sizeof(buf), buf, path, ":text_color:e");
	if (xml_doc.NavigateToNode(buf, index))
	{
		color = GetColor(xml_doc, buf, index, 0x00);
		pWnd->SetStateTextColor(color, S_Enabled);
	}

	strconcat(sizeof(buf), buf, path, ":text_color:d");
	if (xml_doc.NavigateToNode(buf, index))
	{
		color = GetColor(xml_doc, buf, index, 0x00);
		pWnd->SetStateTextColor(color, S_Disabled);
	}

	strconcat(sizeof(buf), buf, path, ":text_color:t");
	if (xml_doc.NavigateToNode(buf, index))
	{
		color = GetColor(xml_doc, buf, index, 0x00);
		pWnd->SetStateTextColor(color, S_Touched);
	}

	strconcat(sizeof(buf), buf, path, ":text_color:h");
	if (xml_doc.NavigateToNode(buf, index))
	{
		color = GetColor(xml_doc, buf, index, 0x00);
		pWnd->SetStateTextColor(color, S_Highlighted);
	}


	InitMultiTexture(xml_doc, path, index, pWnd);
	InitTextureOffset(xml_doc, path, index, pWnd);
	InitSound(xml_doc, path, index, pWnd);

	LPCSTR accel = xml_doc.ReadAttrib(path, index, "accel", NULL);
	if (accel)
	{
		int acc = keyname_to_dik(accel);
		pWnd->SetAccelerator(acc, 0);
	}
	accel = xml_doc.ReadAttrib(path, index, "accel_ext", NULL);
	if (accel)
	{
		int acc = keyname_to_dik(accel);
		pWnd->SetAccelerator(acc, 1);
	}

	LPCSTR text_hint = xml_doc.ReadAttrib(path, index, "hint", NULL);
	if (text_hint)
		pWnd->m_hint_text = CStringTable().translate(text_hint);

	return true;
}

bool CUIXmlInit::InitTabButtonMP(CUIXml& xml_doc, LPCSTR path, int index, CUITabButtonMP* pWnd)
{
	Init3tButton(xml_doc, path, index, pWnd);

	string256 buff;
	strconcat(sizeof(buff), buff, path, ":idention");

	if (xml_doc.NavigateToNode(buff, index))
	{
		pWnd->m_text_ident_cursor_over.x = xml_doc.ReadAttribFlt(buff, index, "over_x", 0);
		pWnd->m_text_ident_cursor_over.y = xml_doc.ReadAttribFlt(buff, index, "over_y", 0);

		pWnd->m_text_ident_normal.x = xml_doc.ReadAttribFlt(buff, index, "normal_x", 0);
		pWnd->m_text_ident_normal.y = xml_doc.ReadAttribFlt(buff, index, "normal_y", 0);
	}

	strconcat(sizeof(buff), buff, path, ":hint");

	if (xml_doc.NavigateToNode(buff, index))
	{
		pWnd->CreateHint();
		InitStatic(xml_doc, buff, index, pWnd->m_hint);
	}

	return true;
}


bool CUIXmlInit::InitSound(CUIXml& xml_doc, LPCSTR path, int index, CUI3tButton* pWnd)
{
	string256 sound_h;
	string256 sound_t;
	strconcat(sizeof(sound_h), sound_h, path, ":sound_h");
	strconcat(sizeof(sound_t), sound_t, path, ":sound_t");

	shared_str sound_h_result = xml_doc.Read(sound_h, index, "");
	shared_str sound_t_result = xml_doc.Read(sound_t, index, "");

	if (xr_strlen(sound_h_result) != 0)
		pWnd->InitSoundH(*sound_h_result);

	if (xr_strlen(sound_t_result) != 0)
		pWnd->InitSoundT(*sound_t_result);

	return true;
}

bool CUIXmlInit::InitDragDropListEx(CUIXml& xml_doc, LPCSTR path, int index, CUIDragDropListEx* pWnd)
{
	R_ASSERT4(xml_doc.NavigateToNode(path,index), "XML node not found", path, xml_doc.m_xml_file_name);

	Fvector2 pos, size;
	pos.x = xml_doc.ReadAttribFlt(path, index, "x");
	pos.y = xml_doc.ReadAttribFlt(path, index, "y");
	size.x = xml_doc.ReadAttribFlt(path, index, "width");
	size.y = xml_doc.ReadAttribFlt(path, index, "height");

	InitAlignment(xml_doc, path, index, pos.x, pos.y, pWnd);


	pWnd->InitDragDropList(pos, size);

	Ivector2 w_cell_sz, w_cells, w_cell_sp;

	w_cell_sz.x = xml_doc.ReadAttribInt(path, index, "cell_width");
	w_cell_sz.y = xml_doc.ReadAttribInt(path, index, "cell_height");
	w_cells.y = xml_doc.ReadAttribInt(path, index, "rows_num");
	w_cells.x = xml_doc.ReadAttribInt(path, index, "cols_num");

	w_cell_sp.x = xml_doc.ReadAttribInt(path, index, "cell_sp_x");
	w_cell_sp.y = xml_doc.ReadAttribInt(path, index, "cell_sp_y");

	pWnd->SetCellSize(w_cell_sz);
	pWnd->SetCellsSpacing(w_cell_sp);
	pWnd->SetStartCellsCapacity(w_cells);

	int tmp = xml_doc.ReadAttribInt(path, index, "unlimited", 0);
	pWnd->SetAutoGrow(tmp != 0);
	tmp = xml_doc.ReadAttribInt(path, index, "group_similar", 0);
	pWnd->SetGrouping(tmp != 0);
	tmp = xml_doc.ReadAttribInt(path, index, "custom_placement", 1);
	pWnd->SetCustomPlacement(tmp != 0);

	tmp = xml_doc.ReadAttribInt(path, index, "vertical_placement", 0);
	pWnd->SetVerticalPlacement(tmp != 0);

	tmp = xml_doc.ReadAttribInt(path, index, "always_show_scroll", 0);
	pWnd->SetAlwaysShowScroll(tmp != 0);

	tmp = xml_doc.ReadAttribInt(path, index, "condition_progress_bar", 0);
	pWnd->SetConditionProgBarVisibility(tmp != 0);

	tmp = xml_doc.ReadAttribInt(path, index, "virtual_cells", 0);
	pWnd->SetVirtualCells(tmp != 0);

	if (tmp != 0)
	{
		xr_string vc_vert_align = xml_doc.ReadAttrib(path, index, "vc_vert_align", "");
		pWnd->SetCellsVertAlignment(vc_vert_align);
		xr_string vc_horiz_align = xml_doc.ReadAttrib(path, index, "vc_horiz_align", "");
		pWnd->SetCellsHorizAlignment(vc_horiz_align);
	}


	pWnd->back_color = GetColor(xml_doc, path, index, 0xFFFFFFFF);

	return true;
}

bool CUIXmlInit::InitProgressBar(CUIXml& xml_doc, LPCSTR path,
                                 int index, CUIProgressBar* pWnd)
{
	XML_NODE* node = xml_doc.NavigateToNode(path, index);
	R_ASSERT4(node, "XML node not found", path, xml_doc.m_xml_file_name);

	InitAutoStaticGroupNode(xml_doc, node, pWnd);

	Fvector2 pos, size;
	pos.x = xml_doc.ReadAttribFlt(node, "x", 0.0f);
	pos.y = xml_doc.ReadAttribFlt(node, "y", 0.0f);

	InitAlignmentNode(xml_doc, node, pos.x, pos.y, pWnd);

	size.x = xml_doc.ReadAttribFlt(node, "width", 0.0f);
	size.y = xml_doc.ReadAttribFlt(node, "height", 0.0f);

	CUIProgressBar::EOrientMode mode = CUIProgressBar::om_vert;
	int mode_horz = xml_doc.ReadAttribInt(node, "horz", 0);
	LPCSTR mode_str = xml_doc.ReadAttrib(node, "mode", "");
	if (mode_horz == 1) // om_horz
	{
		mode = CUIProgressBar::om_horz;
	}
	else if (stricmp(mode_str, "horz") == 0) { mode = CUIProgressBar::om_horz; }
	else if (stricmp(mode_str, "vert") == 0) { mode = CUIProgressBar::om_vert; }
	else if (stricmp(mode_str, "back") == 0) { mode = CUIProgressBar::om_back; }
	else if (stricmp(mode_str, "down") == 0) { mode = CUIProgressBar::om_down; }

	pWnd->InitProgressBar(pos, size, mode);

    if (xml_doc.ReadAttribInt(node, "snap_no_delay", 0) == 1)
    {
        pWnd->SetSnapNoDelay(true);
    }

	float min = xml_doc.ReadAttribFlt(node, "min", 0.0f);
	float max = xml_doc.ReadAttribFlt(node, "max", 0.0f);
	float ppos = xml_doc.ReadAttribFlt(node, "pos", 0.0f);

	pWnd->SetRange(min, max);
	pWnd->SetProgressPos(ppos);
	pWnd->m_inertion = xml_doc.ReadAttribFlt(node, "inertion", 0.0f);

	// progress
	XML_NODE* prog_node = node->FirstChild("progress");
	if (!prog_node)
		return false;

	InitStaticNode(xml_doc, prog_node, &pWnd->m_UIProgressItem);
	pWnd->m_UIProgressItem.SetWndSize(pWnd->GetWndSize());

	// background
	if (XML_NODE* bg_node = node->FirstChild("background"))
	{
		InitStaticNode(xml_doc, bg_node, &pWnd->m_UIBackgroundItem);
		pWnd->m_bBackgroundPresent = true;
		pWnd->m_UIBackgroundItem.SetWndSize(pWnd->GetWndSize());
	}

	if (XML_NODE* min_c = node->FirstChild("min_color"))
	{
		pWnd->m_bUseColor = true;
		pWnd->m_minColor.set(GetColorNode(xml_doc, min_c, 0xff));
		pWnd->m_middleColor.set(GetColorNode(xml_doc, node->FirstChild("middle_color"), 0xff));
		pWnd->m_maxColor.set(GetColorNode(xml_doc, node->FirstChild("max_color"), 0xff));
	}

	return true;
}

bool CUIXmlInit::InitProgressShape(CUIXml& xml_doc, LPCSTR path, int index, CUIProgressShape* pWnd)
{
	R_ASSERT4(xml_doc.NavigateToNode(path,index), "XML node not found", path, xml_doc.m_xml_file_name);

	InitStatic(xml_doc, path, index, pWnd);

	if (xml_doc.ReadAttribInt(path, index, "text"))
		pWnd->SetTextVisible(true);

	string256 _path;

	if (xml_doc.NavigateToNode(strconcat(sizeof(_path), _path, path, ":back"), index))
	{
		R_ASSERT2(0, "unused <back> node in progress shape ");
	}


	if (xml_doc.NavigateToNode(strconcat(sizeof(_path), _path, path, ":front"), index))
	{
		R_ASSERT2(0, "unused <front> node in progress shape ");
	}
	//    InitStatic(xml_doc, strconcat(sizeof(_path),_path, path, ":front"), index, pWnd->m_pTexture);

	pWnd->m_sectorCount = xml_doc.ReadAttribInt(path, index, "sector_count", 8);
	pWnd->m_bClockwise = xml_doc.ReadAttribInt(path, index, "clockwise") ? true : false;

	pWnd->m_blend = (xml_doc.ReadAttribInt(path, index, "blend", 1) == 1) ? true : false;
	pWnd->m_angle_begin = xml_doc.ReadAttribFlt(path, index, "begin_angle", 0.0f);
	pWnd->m_angle_end = xml_doc.ReadAttribFlt(path, index, "end_angle", PI_MUL_2);

	return true;
}

void CUIXmlInit::InitAutoStaticGroup(CUIXml& xml_doc, LPCSTR path, int index, CUIWindow* pParentWnd)
{
	XML_NODE* _stored_root = xml_doc.GetLocalRoot();
	xml_doc.SetLocalRoot(xml_doc.NavigateToNode(path, index));

	XML_NODE* curr_root = xml_doc.GetLocalRoot();
	if (!curr_root)
		curr_root = xml_doc.GetRoot();

	XML_NODE* node = curr_root->IterateChildren(NULL);
	int cnt_static = 0;
	int cnt_frameline = 0;
	int cnt_framewindow = 0;
	int cnt_text = 0;
	string512 buff;

	while (node)
	{
		LPCSTR node_name = node->Value();
		if (0 == stricmp(node_name, "auto_static"))
		{
			CUIStatic* pUIStatic = xr_new<CUIStatic>();
			InitStatic(xml_doc, "auto_static", cnt_static, pUIStatic);
			xr_sprintf(buff, "auto_static_%d", cnt_static);
			pUIStatic->SetWindowName(buff);
			pUIStatic->SetAutoDelete(true);
			pParentWnd->AttachChild(pUIStatic);

			++cnt_static;
		}
		else if (0 == stricmp(node_name, "auto_frameline"))
		{
			CUIFrameLineWnd* pUIFrameline = xr_new<CUIFrameLineWnd>();
			InitFrameLine(xml_doc, "auto_frameline", cnt_frameline, pUIFrameline);
			xr_sprintf(buff, "auto_frameline_%d", cnt_frameline);
			pUIFrameline->SetWindowName(buff);
			pUIFrameline->SetAutoDelete(true);
			pParentWnd->AttachChild(pUIFrameline);

			++cnt_frameline;
		}
		else if (0 == _stricmp(node_name, "auto_framewindow"))
		{
			CUIFrameWindow* pUIFramewindow = xr_new<CUIFrameWindow>();
			InitFrameWindow(xml_doc, "auto_framewindow", cnt_framewindow, pUIFramewindow);
			xr_sprintf(buff, "auto_framewindow_%d", cnt_framewindow);
			pUIFramewindow->SetWindowName(buff);
			pUIFramewindow->SetAutoDelete(true);
			pParentWnd->AttachChild(pUIFramewindow);

			++cnt_framewindow;
		}
		else if (0 == stricmp(node_name, "auto_text"))
		{
			++cnt_text;
		}
		node = curr_root->IterateChildren(node);
	}
	/*
		CUIStatic* pUIStatic				= NULL;
		string64							sname;
		for(int i=0; i<items_num; i++)
		{
			pUIStatic						= xr_new<CUIStatic>();
			InitStatic						(xml_doc, "auto_static", i, pUIStatic);
			xr_sprintf						(sname,"auto_static_%d", i);
			pUIStatic->SetWindowName		(sname);
			pUIStatic->SetAutoDelete		(true);
			pParentWnd->AttachChild			(pUIStatic);
			pUIStatic						= NULL;
		}
	*/
	xml_doc.SetLocalRoot(_stored_root);
}

void CUIXmlInit::InitAutoFrameLineGroup(CUIXml& xml_doc, LPCSTR path, int index, CUIWindow* pParentWnd)
{
	int items_num = xml_doc.GetNodesNum(path, index, "auto_frameline");
	if (items_num == 0)
	{
		return;
	}
	XML_NODE* _stored_root = xml_doc.GetLocalRoot();
	xml_doc.SetLocalRoot(xml_doc.NavigateToNode(path, index));

	CUIFrameLineWnd* pUIFL = NULL;
	string64 sname;
	for (int i = 0; i < items_num; ++i)
	{
		pUIFL = xr_new<CUIFrameLineWnd>();
		InitFrameLine(xml_doc, "auto_frameline", i, pUIFL);
		xr_sprintf(sname, "auto_frameline_%d", i);
		pUIFL->SetWindowName(sname);
		pUIFL->SetAutoDelete(true);
		pParentWnd->AttachChild(pUIFL);
		pUIFL = NULL;
	}

	xml_doc.SetLocalRoot(_stored_root);
}

bool CUIXmlInit::InitFont(CUIXml& xml_doc, LPCSTR path, int index, u32& color, CGameFont*& pFnt)
{
	color = GetColor(xml_doc, path, index, 0xff);

	LPCSTR font_name = xml_doc.ReadAttrib(path, index, "font", NULL);
	if (!font_name)
	{
		pFnt = NULL;
		return false;
	}
	else
	{
		if (!xr_strcmp(font_name, GRAFFITI19_FONT_NAME))
		{
			pFnt = UI().Font().pFontGraffiti19Russian;
		}
		else if (!xr_strcmp(font_name, GRAFFITI22_FONT_NAME))
		{
			pFnt = UI().Font().pFontGraffiti22Russian;
		}
		else if (!xr_strcmp(font_name, GRAFFITI32_FONT_NAME))
		{
			pFnt = UI().Font().pFontGraffiti32Russian;
		}
		else if (!xr_strcmp(font_name, GRAFFITI50_FONT_NAME))
		{
			pFnt = UI().Font().pFontGraffiti50Russian;
		}
		else if (!xr_strcmp(font_name, "arial_14"))
		{
			pFnt = UI().Font().pFontArial14;
		}
		else if (!xr_strcmp(font_name, MEDIUM_FONT_NAME))
		{
			pFnt = UI().Font().pFontMedium;
		}
		else if (!xr_strcmp(font_name, SMALL_FONT_NAME))
		{
			pFnt = UI().Font().pFontStat;
		}
		else if (!xr_strcmp(font_name, LETTERICA16_FONT_NAME))
		{
			pFnt = UI().Font().pFontLetterica16Russian;
		}
		else if (!xr_strcmp(font_name, LETTERICA18_FONT_NAME))
		{
			pFnt = UI().Font().pFontLetterica18Russian;
		}
		else if (!xr_strcmp(font_name, LETTERICA25_FONT_NAME))
		{
			pFnt = UI().Font().pFontLetterica25;
		}
		else if (!xr_strcmp(font_name, DI_FONT_NAME))
		{
			pFnt = UI().Font().pFontDI;
		}
		else
		{
			R_ASSERT3(0, "unknown font", font_name);
			pFnt = NULL;
		}
	}
	return true;
}

static float AnchorFactor(LPCSTR align, LPCSTR lead, LPCSTR trail)
{
	if (0 == xr_strcmp(align, lead))
		return 0.0f;
	if (0 == xr_strcmp(align, trail))
		return 1.0f;
	return 0.5f;
}

bool CUIXmlInit::InitTabControl(CUIXml& xml_doc, LPCSTR path, int index, CUITabControl* pWnd)
{
	R_ASSERT4(xml_doc.NavigateToNode(path,index), "XML node not found", path, xml_doc.m_xml_file_name);

	bool status = true;

	status &= InitWindow(xml_doc, path, index, pWnd);
	InitOptionsItem(xml_doc, path, index, pWnd);
	int tabsCount = xml_doc.GetNodesNum(path, index, "button");
	int radio = xml_doc.ReadAttribInt(path, index, "radio");

	XML_NODE* tab_node = xml_doc.NavigateToNode(path, index);
	xml_doc.SetLocalRoot(tab_node);

	// Optional icon slot shared by every tab: width/height cap the icon size, the per-tab <icon> art
	// being fitted inside with aspect kept; align/vert_align snap the fitted icon's own anchor point
	// onto the same point of the tab, and x/y offset it from there. Every default centres, so a strip
	// declaring no slot needs no special case here. Must be read before the first SetTabIcon.
	Fvector2 icon_pos, icon_box, icon_anchor;
	icon_pos.set(xml_doc.ReadAttribFlt("icon_layout", 0, "x", 0.0f),
	             xml_doc.ReadAttribFlt("icon_layout", 0, "y", 0.0f));
	icon_box.set(xml_doc.ReadAttribFlt("icon_layout", 0, "width", 0.0f),
	             xml_doc.ReadAttribFlt("icon_layout", 0, "height", 0.0f));
	icon_anchor.set(AnchorFactor(xml_doc.ReadAttrib("icon_layout", 0, "align", ""), "l", "r"),
	                AnchorFactor(xml_doc.ReadAttrib("icon_layout", 0, "vert_align", ""), "t", "b"));
	pWnd->SetIconLayout(icon_pos, icon_box, icon_anchor);

	CUITabButton* newButton;

	for (int i = 0; i < tabsCount; ++i)
	{
		newButton = radio ? xr_new<CUIRadioButton>() : xr_new<CUITabButton>();
		status &= Init3tButton(xml_doc, "button", i, newButton);
		newButton->m_btn_id = xml_doc.ReadAttrib("button", i, "id");
		R_ASSERT3(newButton->m_btn_id.size(), xml_doc.m_xml_file_name, path);
		pWnd->AddItem(newButton);

		LPCSTR icon = xml_doc.Read("button:icon", i, NULL);
		if (icon && !pWnd->SetTabIcon(newButton->m_btn_id.c_str(), icon))
			Msg("! [%s] tab [%s]: <icon> art [%s] not found", xml_doc.m_xml_file_name,
			    newButton->m_btn_id.c_str(), icon);
	}

	// Optional skin-authored scroll arrows, written as plain buttons. A non-zero x or y pins that axis
	// where the skin put it, zero leaves it to the strip; a node without its own <text> stays glyphless,
	// the art being the arrow itself.
	static const LPCSTR arrow_node[2] = {"arrow_left", "arrow_right"};
	for (int s = 0; s < 2; ++s)
	{
		if (!xml_doc.NavigateToNode(arrow_node[s], 0))
			continue;

		CUIScrollArrowButton* arrow = xr_new<CUIScrollArrowButton>();
		status &= Init3tButton(xml_doc, arrow_node[s], 0, arrow);

		LPCSTR glyph = arrow->TextItemControl()->GetText();
		const bool sized = arrow->GetWndSize().x > 0.0f && arrow->GetWndSize().y > 0.0f;
		const bool faced = arrow->m_bTextureEnable || (glyph && xr_strlen(glyph));
		if (sized && faced)
			pWnd->SetScrollArrow(s, arrow);
		else
		{
			Msg("! [%s] <%s> needs a positive width/height and a texture or text, ignored",
				xml_doc.m_xml_file_name, arrow_node[s]);
			xr_delete(arrow);
		}
	}

	xml_doc.SetLocalRoot(xml_doc.GetRoot());

	return status;
}

//////////////////////////////////////////////////////////////////////////

bool CUIXmlInit::InitFrameLine(CUIXml& xml_doc, LPCSTR path, int index, CUIFrameLineWnd* pWnd)
{
	R_ASSERT3(xml_doc.NavigateToNode(path,index), "XML node not found", path);

	string256 buf;

	bool stretch_flag = xml_doc.ReadAttribInt(path, index, "stretch") ? true : false;
	R_ASSERT(stretch_flag==false);
	//.	pWnd->SetStretchTexture( stretch_flag );

	Fvector2 pos, size;
	pos.x = xml_doc.ReadAttribFlt(path, index, "x");
	pos.y = xml_doc.ReadAttribFlt(path, index, "y");

	InitAlignment(xml_doc, path, index, pos.x, pos.y, pWnd);

	size.x = xml_doc.ReadAttribFlt(path, index, "width");
	size.y = xml_doc.ReadAttribFlt(path, index, "height");
	bool vertical = !!xml_doc.ReadAttribInt(path, index, "vertical");

	strconcat(sizeof(buf), buf, path, ":texture");
	shared_str base_name = xml_doc.Read(buf, index, NULL);

	VERIFY(base_name);

	u32 color = GetColor(xml_doc, buf, index, 0xff);
	pWnd->SetTextureColor(color);

	InitWindow(xml_doc, path, index, pWnd);
	pWnd->InitFrameLineWnd(*base_name, pos, size, !vertical);
	return true;
}

bool CUIXmlInit::InitCustomEdit(CUIXml& xml_doc, LPCSTR path, int index, CUICustomEdit* pWnd)
{
	InitStatic(xml_doc, path, index, pWnd);
	pWnd->InitCustomEdit(pWnd->GetWndPos(), pWnd->GetWndSize());

	string256 foo;
	u32 color;
	strconcat(sizeof(foo), foo, path, ":text_color:e");
	if (xml_doc.NavigateToNode(foo, index))
	{
		color = GetColor(xml_doc, foo, index, 0x00);
		pWnd->TextItemControl()->SetTextColor(color);
	}

	int max_count = xml_doc.ReadAttribInt(path, index, "max_symb_count", 0);
	bool num_only = (xml_doc.ReadAttribInt(path, index, "num_only", 0) == 1);
	bool read_only = (xml_doc.ReadAttribInt(path, index, "read_only", 0) == 1);
	bool file_name_mode = (xml_doc.ReadAttribInt(path, index, "file_name_mode", 0) == 1);

	if (file_name_mode || read_only || num_only || 0 < max_count)
	{
		if (max_count <= 0)
		{
			max_count = 32;
		}
		pWnd->Init(max_count, num_only, read_only, file_name_mode);
	}

	if (xml_doc.ReadAttribInt(path, index, "password", 0))
	{
		pWnd->SetPasswordMode();
	}
	return true;
}

bool CUIXmlInit::InitEditBox(CUIXml& xml_doc, LPCSTR path, int index, CUIEditBox* pWnd)
{
	InitCustomEdit(xml_doc, path, index, pWnd);

	InitTexture(xml_doc, path, index, pWnd);
	InitOptionsItem(xml_doc, path, index, pWnd);

	return true;
}

//////////////////////////////////////////////////////////////////////////

bool CUIXmlInit::InitAnimatedStatic(CUIXml& xml_doc, const char* path, int index, CUIAnimatedStatic* pWnd)
{
	R_ASSERT4(xml_doc.NavigateToNode(path,index), "XML node not found", path, xml_doc.m_xml_file_name);

	InitStatic(xml_doc, path, index, pWnd);

	float x = xml_doc.ReadAttribFlt(path, index, "x_offset", 0);
	float y = xml_doc.ReadAttribFlt(path, index, "y_offset", 0);
	u32 framesCount = static_cast<u32>(xml_doc.ReadAttribInt(path, index, "frames", 0));
	u32 animDuration = static_cast<u32>(xml_doc.ReadAttribInt(path, index, "duration", 0));
	u32 animCols = static_cast<u32>(xml_doc.ReadAttribInt(path, index, "columns", 0));
	float frameWidth = xml_doc.ReadAttribFlt(path, index, "frame_width", 0);
	float frameHeight = xml_doc.ReadAttribFlt(path, index, "frame_height", 0);
	bool cyclic = !!xml_doc.ReadAttribInt(path, index, "cyclic", 0);
	bool play = !!xml_doc.ReadAttribInt(path, index, "autoplay", 0);

	pWnd->SetFrameDimentions(frameWidth, frameHeight);
	pWnd->SetFramesCount(framesCount);
	pWnd->m_bCyclic = cyclic;
	pWnd->SetAnimCols(animCols);
	pWnd->SetAnimationDuration(animDuration);
	pWnd->SetOffset(x, y);
	pWnd->SetAnimPos(0.0f);
	if (play) pWnd->Play();

	return true;
}

bool CUIXmlInit::InitSleepStatic(CUIXml& xml_doc, const char* path, int index, CUISleepStatic* pWnd)
{
	R_ASSERT4(xml_doc.NavigateToNode(path,index), "XML node not found", path, xml_doc.m_xml_file_name);

	InitStatic(xml_doc, path, index, pWnd);

	return true;
}

bool CUIXmlInit::InitTexture(CUIXml& xml_doc, LPCSTR path, int index, ITextureOwner* pWnd)
{
	XML_NODE* node = (path && path[0] != 0)
		? xml_doc.NavigateToNode(path, index)
		: (xml_doc.GetLocalRoot() ? xml_doc.GetLocalRoot() : xml_doc.GetRoot());
	return InitTextureNode(xml_doc, node, pWnd);
}

bool CUIXmlInit::InitTextureOffset(CUIXml& xml_doc, LPCSTR path, int index, CUIStatic* pWnd)
{
	if (0 == xr_strcmp(path, ""))
	{
		XML_NODE* off_node = xml_doc.NavigateToNode("texture_offset", index);
		float x = off_node ? xml_doc.ReadAttribFlt(off_node, "x", 0.0f) : 0.0f;
		float y = off_node ? xml_doc.ReadAttribFlt(off_node, "y", 0.0f) : 0.0f;
		pWnd->SetTextureOffset(x, y);
		return true;
	}
	XML_NODE* node = xml_doc.NavigateToNode(path, index);
	InitTextureOffsetNode(xml_doc, node, pWnd);
	return true;
}

bool CUIXmlInit::InitMultiTexture(CUIXml& xml_doc, LPCSTR path, int index, CUI3tButton* pWnd)
{
	string256 buff;
	bool success = false;

	strconcat(sizeof(buff), buff, path, ":texture");
	shared_str texture = xml_doc.Read(buff, index, NULL);

	if (texture.size() > 0)
	{
		pWnd->InitTexture(*texture);
		return true;
	}

	strconcat(sizeof(buff), buff, path, ":texture_e");
	texture = xml_doc.Read(buff, index, NULL);
	if (texture.size())
	{
		if (pWnd->m_background)
		{
			pWnd->m_background->InitState(S_Enabled, texture.c_str());
		}
		else if (pWnd->m_back_frameline)
		{
			pWnd->m_back_frameline->InitState(S_Enabled, texture.c_str(), pWnd->vertical);
		}
		else if (pWnd->m_back_framewindow)
		{
			pWnd->m_back_framewindow->InitState(S_Enabled, texture.c_str());
		}
		success = true;
	}

	strconcat(sizeof(buff), buff, path, ":texture_t");
	texture = xml_doc.Read(buff, index, NULL);
	if (texture.size())
	{
		if (pWnd->m_background)
		{
			pWnd->m_background->InitState(S_Touched, texture.c_str());
		}
		else if (pWnd->m_back_frameline)
		{
			pWnd->m_back_frameline->InitState(S_Touched, texture.c_str(), pWnd->vertical);
		}
		else if (pWnd->m_back_framewindow)
		{
			pWnd->m_back_framewindow->InitState(S_Touched, texture.c_str());
		}
		success = true;
	}

	strconcat(sizeof(buff), buff, path, ":texture_d");
	texture = xml_doc.Read(buff, index, NULL);
	if (texture.size())
	{
		if (pWnd->m_background)
		{
			pWnd->m_background->InitState(S_Disabled, texture.c_str());
		}
		else if (pWnd->m_back_frameline)
		{
			pWnd->m_back_frameline->InitState(S_Disabled, texture.c_str(), pWnd->vertical);
		}
		else if (pWnd->m_back_framewindow)
		{
			pWnd->m_back_framewindow->InitState(S_Disabled, texture.c_str());
		}
		success = true;
	}

	strconcat(sizeof(buff), buff, path, ":texture_h");
	texture = xml_doc.Read(buff, index, NULL);
	if (texture.size())
	{
		if (pWnd->m_background)
		{
			pWnd->m_background->InitState(S_Highlighted, texture.c_str());
		}
		else if (pWnd->m_back_frameline)
		{
			pWnd->m_back_frameline->InitState(S_Highlighted, texture.c_str(), pWnd->vertical);
		}
		else if (pWnd->m_back_framewindow)
		{
			pWnd->m_back_framewindow->InitState(S_Highlighted, texture.c_str());
		}
		success = true;
	}

	if (success)
		pWnd->TextureOn();

	return success;
}


float CUIXmlInit::ApplyAlignX(float coord, u32 align)
{
	return coord;
}

//////////////////////////////////////////////////////////////////////////

float CUIXmlInit::ApplyAlignY(float coord, u32 align)
{
	return coord;
}

//////////////////////////////////////////////////////////////////////////

void CUIXmlInit::ApplyAlign(float& x, float& y, u32 align)
{
	x = ApplyAlignX(x, align);
	y = ApplyAlignY(y, align);
}

//////////////////////////////////////////////////////////////////////////

bool CUIXmlInit::InitAlignment(CUIXml& xml_doc, const char* path,
                               int index, float& x, float& y, CUIWindow* pWnd)
{
	XML_NODE* node = xml_doc.NavigateToNode(path, index);
	return InitAlignmentNode(xml_doc, node, x, y, pWnd);
}

//////////////////////////////////////////////////////////////////////////

void CUIXmlInit::InitColorDefs()
{
	if (NULL != m_pColorDefs) return;

	m_pColorDefs = xr_new<ColorDefs>();

	CUIXml uiXml;
	uiXml.Load(CONFIG_PATH, UI_PATH, COLOR_DEFINITIONS);

	int num = uiXml.GetNodesNum("colors", 0, "color");

	shared_str name;
	int r, b, g, a;

	for (int i = 0; i < num; ++i)
	{
		name = uiXml.ReadAttrib("color", i, "name", "");
		r = uiXml.ReadAttribInt("color", i, "r", 0);
		g = uiXml.ReadAttribInt("color", i, "g", 0);
		b = uiXml.ReadAttribInt("color", i, "b", 0);
		a = uiXml.ReadAttribInt("color", i, "a", 255);

		(*m_pColorDefs)[name] = color_argb(a, r, g, b);
	}
}

bool CUIXmlInit::InitScrollView(CUIXml& xml_doc, LPCSTR path, int index, CUIScrollView* pWnd)
{
	R_ASSERT4(xml_doc.NavigateToNode(path,index), "XML node not found", path, xml_doc.m_xml_file_name);

	InitWindow(xml_doc, path, index, pWnd);
	pWnd->SetRightIndention(xml_doc.ReadAttribFlt(path, index, "right_ident", 0.0f));
	pWnd->SetLeftIndention(xml_doc.ReadAttribFlt(path, index, "left_ident", 0.0f));
	pWnd->SetUpIndention(xml_doc.ReadAttribFlt(path, index, "top_indent", 0.0f));
	pWnd->SetDownIndention(xml_doc.ReadAttribFlt(path, index, "bottom_indent", 0.0f));

	float vi = xml_doc.ReadAttribFlt(path, index, "vert_interval", 0.0f);
	pWnd->m_vertInterval = (vi);

	bool bInverseDir = (1 == xml_doc.ReadAttribInt(path, index, "inverse_dir", 0));
	pWnd->m_flags.set(CUIScrollView::eInverseDir, bInverseDir);

	pWnd->SetScrollBarProfile(xml_doc.ReadAttrib(path, index, "scroll_profile", "default"));

	pWnd->InitScrollView();

	bool bVertFlip = (1 == xml_doc.ReadAttribInt(path, index, "flip_vert", 0));
	pWnd->SetVertFlip(bVertFlip);

	bool b = (1 == xml_doc.ReadAttribInt(path, index, "always_show_scroll", 1));

	pWnd->SetFixedScrollBar(b);

	b = (1 == xml_doc.ReadAttribInt(path, index, "can_select", 0));

	pWnd->m_flags.set(CUIScrollView::eItemsSelectabe, b);

	/////////////////////////////////////////////////////////////////////
	int tabsCount = xml_doc.GetNodesNum(path, index, "text");

	XML_NODE* _stored_root = xml_doc.GetLocalRoot();
	xml_doc.SetLocalRoot(xml_doc.NavigateToNode(path, index));

	for (int i = 0; i < tabsCount; ++i)
	{
		CUITextWnd* newText = xr_new<CUITextWnd>();
		InitText(xml_doc, "text", i, &newText->TextItemControl());
		newText->SetTextComplexMode(true);
		newText->SetWidth(pWnd->GetDesiredChildWidth());
		newText->AdjustHeightToText();
		pWnd->AddWindow(newText, true);
	}
	xml_doc.SetLocalRoot(_stored_root);
	return true;
}

bool CUIXmlInit::InitListBox(CUIXml& xml_doc, LPCSTR path, int index, CUIListBox* pWnd)
{
	InitScrollView(xml_doc, path, index, pWnd);

	string512 _path;
	u32 t_color;
	CGameFont* pFnt;
	strconcat(sizeof(_path), _path, path, ":font");
	InitFont(xml_doc, _path, index, t_color, pFnt);

	pWnd->SetTextColor(t_color);
	pWnd->SetFont(pFnt);

	float h = xml_doc.ReadAttribFlt(path, index, "item_height", 20.0f);
	pWnd->SetItemHeight(h);

	// demonized: complex mode support for item list
	pWnd->bComplexMode = xml_doc.ReadAttribInt("properties_box:list", 0, "complex_mode", 0);
	pWnd->bLineWrap = xml_doc.ReadAttribInt("properties_box:list", 0, "line_wrap", 1);

	return true;
}

bool CUIXmlInit::InitTrackBar(CUIXml& xml_doc, LPCSTR path, int index, CUITrackBar* pWnd)
{
	InitWindow(xml_doc, path, 0, pWnd);
	pWnd->InitTrackBar(pWnd->GetWndPos(), pWnd->GetWndSize());
	int is_integer = xml_doc.ReadAttribInt(path, index, "is_integer", 0);
	pWnd->SetType(!is_integer);
	InitOptionsItem(xml_doc, path, 0, pWnd);

	int invert = xml_doc.ReadAttribInt(path, index, "invert", 0);
	pWnd->SetInvert(!!invert);
	float step = xml_doc.ReadAttribFlt(path, index, "step", 0.1f);
	pWnd->SetStep(step);


	return true;
}

bool CUIXmlInit::InitComboBox(CUIXml& xml_doc, LPCSTR path, int index, CUIComboBox* pWnd)
{
	u32 color;
	CGameFont* pFont;

	pWnd->SetListLength(xml_doc.ReadAttribInt(path, index, "list_length", 4));

	InitWindow(xml_doc, path, index, pWnd);
	pWnd->InitComboBox(pWnd->GetWndPos(), pWnd->GetWidth());
	InitOptionsItem(xml_doc, path, index, pWnd);

	bool b = (1 == xml_doc.ReadAttribInt(path, index, "always_show_scroll", 1));

	pWnd->m_list_box.SetFixedScrollBar(b);

	string512 _path;
	strconcat(sizeof(_path), _path, path, ":list_font");
	InitFont(xml_doc, _path, index, color, pFont);
	//.	pWnd->SetFont				(pFont);
	pWnd->m_list_box.SetFont(pFont);
	pWnd->m_list_box.SetTextColor(color);

	strconcat(sizeof(_path), _path, path, ":text_color:e");
	if (xml_doc.NavigateToNode(_path, index))
	{
		color = GetColor(xml_doc, _path, index, 0x00);
		pWnd->SetTextColor(color);
	}

	strconcat(sizeof(_path), _path, path, ":text_color:d");
	if (xml_doc.NavigateToNode(_path, index))
	{
		color = GetColor(xml_doc, _path, index, 0x00);
		pWnd->SetTextColorD(color);
	}

	return true;
}

void CUIXmlInit::AssignColor(LPCSTR name, u32 clr)
{
	(*m_pColorDefs)[name] = clr;
}

u32 CUIXmlInit::GetColor(CUIXml& xml_doc, LPCSTR path, int index, u32 def_clr)
{
	XML_NODE* node = xml_doc.NavigateToNode(path, index);
	return GetColorNode(xml_doc, node, def_clr);
}
