#include "stdafx.h"
#pragma hdrstop

#include "xrXMLParser.h"

extern bool XMLLuaCallback(CXml &m_xml, LPCSTR xml_string);

XRXMLPARSER_API CXml::CXml()
	: m_root(NULL),
	  m_pLocalRoot(NULL)
{
}

XRXMLPARSER_API CXml::~CXml()
{
	ClearInternal();
}

void CXml::ClearInternal()
{
	m_Doc.Clear();
	m_root = NULL;
	m_pLocalRoot = NULL;
}

static constexpr u32 kMaxXmlIncludeDepth = 32;

static xr_string MakeXmlIncludeKey(LPCSTR path, LPCSTR filename)
{
	xr_string key;
	if (path)
		key += path;
	key.push_back('|');
	if (filename)
		key += filename;
	return key.ToLowerCase();
}

static void ParseFileImpl(LPCSTR path, CMemoryWriter& W, IReader* F, CXml* xml, u32 depth, xr_vector<xr_string>& includeStack)
{
	R_ASSERT2(depth < kMaxXmlIncludeDepth, "XML #include recursion depth limit exceeded (possible cyclic include)");
	string4096 str;

	auto parseIncludedFile = [&](LPCSTR target_name, LPCSTR orig_inc_name)
	{
		xr_string key = MakeXmlIncludeKey(path, target_name);
		if (std::find(includeStack.begin(), includeStack.end(), key) != includeStack.end())
		{
			string1024 err;
			xr_sprintf(err, sizeof(err), "XML file[%s] parsing failed. Cyclic #include detected:[%s]", path, target_name);
			R_ASSERT2(false, err);
			return;
		}

		IReader* I = FS.r_open(path, target_name);
		if (!I)
		{
			string1024 err;
			xr_sprintf(err, sizeof(err), "XML file[%s] parsing failed. Can't find include file:[%s]", path, orig_inc_name);
			R_ASSERT2(false, err);
			return;
		}

		includeStack.push_back(std::move(key));
		ParseFileImpl(path, W, I, xml, depth + 1, includeStack);
		includeStack.pop_back();
		FS.r_close(I);
	};

	while (!F->eof())
	{
		F->r_string(str, sizeof(str));

		if (str[0] && (str[0] == '#') && strstr(str, "#include"))
		{
			string256 inc_name;
			if (_GetItem(str, 1, inc_name, '"'))
			{
				if (strstr(inc_name, "*.xml"))
				{
					FS_FileSet fset;
					FS.file_list(fset, path, FS_ListFiles, inc_name);

					for (FS_FileSet::iterator it = fset.begin(); it != fset.end(); it++)
					{
						LPCSTR file_name = it->name.c_str();

						if (file_name == strstr(file_name, "ui\\"))
						{
							shared_str fn = xml->correct_file_name("ui", strchr(file_name, '\\') + 1);
							string_path buff;
							strconcat(sizeof(buff), buff, "ui\\", fn.c_str());
							parseIncludedFile(buff, inc_name);
						}
						else
						{
							parseIncludedFile(it->name.c_str(), inc_name);
						}
					}
				}
				else if (inc_name == strstr(inc_name, "ui\\"))
				{
					shared_str fn = xml->correct_file_name("ui", strchr(inc_name, '\\') + 1);
					string_path buff;
					strconcat(sizeof(buff), buff, "ui\\", fn.c_str());
					if (FS.exist(path, buff))
						parseIncludedFile(buff, inc_name);
					else
						parseIncludedFile(inc_name, inc_name);
				}
				else
				{
					parseIncludedFile(inc_name, inc_name);
				}
			}
		}
		else
			W.w_string(str);
	}
}

void ParseFile(LPCSTR path, CMemoryWriter& W, IReader* F, CXml* xml)
{
	xr_vector<xr_string> includeStack;
	if (xml && xml->m_xml_file_name[0])
		includeStack.push_back(MakeXmlIncludeKey(path, xml->m_xml_file_name));
	ParseFileImpl(path, W, F, xml, 0, includeStack);
}

void CXml::Load(LPCSTR path_alias, LPCSTR path, LPCSTR _xml_filename)
{
	shared_str fn = correct_file_name(path, _xml_filename);

	string_path str;
	xr_sprintf(str, "%s\\%s", path, *fn);
	return Load(path_alias, str);
}

//инициализация и загрузка XML файла
void CXml::Load(LPCSTR path, LPCSTR xml_filename)
{
	ClearInternal();
	xr_strcpy(m_xml_file_name, xml_filename);
	// Load and parse xml file

	IReader* F = FS.r_open(path, xml_filename);
	R_ASSERT2(F, xml_filename);

	CMemoryWriter W;
	ParseFile(path, W, F, this);
	W.w_stringZ("");
	FS.r_close(F);

	// Parse the raw text only if the Lua callback did not load its result
	if (XMLLuaCallback(*this, (LPCSTR)W.pointer()))
		return;

	m_Doc.Parse(&m_Doc, (LPCSTR)W.pointer());
	if (m_Doc.Error())
	{
		string1024 str;
		xr_sprintf(str, "XML file:%s value:%s errDescr:%s", m_xml_file_name, m_Doc.Value(), m_Doc.ErrorDesc());
		R_ASSERT2(false, str);
	}

	m_root = m_Doc.FirstChildElement();
}

void CXml::LoadFromString(LPCSTR xml_string)
{
	ClearInternal();
	m_Doc.Parse(&m_Doc, xml_string);
	if (m_Doc.Error())
	{
		string1024 str;
		xr_sprintf(str, "XML file:%s value:%s errDescr:%s", m_xml_file_name, m_Doc.Value(), m_Doc.ErrorDesc());
		R_ASSERT2(false, str);
	}

	m_root = m_Doc.FirstChildElement();
}

XML_NODE* CXml::NavigateToNode(XML_NODE* start_node, LPCSTR path, int node_index)
{
	R_ASSERT3(start_node && path, "NavigateToNode failed in XML file ", m_xml_file_name);

	// Fast path: skip leading ':' delimiters
	LPCSTR p = path;
	while (*p == ':')
		++p;
	if (!*p)
		return NULL;

	// Fast path for single-segment paths (most common in UI XML loading: no copy, no strtok)
	LPCSTR sep = strchr(p, ':');
	if (!sep)
	{
		XML_NODE* node = start_node->FirstChild(p);
		for (int tmp = 0; tmp < node_index && node; ++tmp)
			node = start_node->IterateChildren(p, node);
		return node;
	}

	// Multi-segment path: walk ':' segments in place without 520-byte buffer zeroing or strtok
	char seg[256];
	size_t len = size_t(sep - p);
	VERIFY(len < sizeof(seg));
	if (len >= sizeof(seg))
		len = sizeof(seg) - 1;
	CopyMemory(seg, p, len);
	seg[len] = 0;

	XML_NODE* node = start_node->FirstChild(seg);
	for (int tmp = 0; tmp < node_index && node; ++tmp)
		node = start_node->IterateChildren(seg, node);

	p = sep + 1;
	while (node && *p)
	{
		while (*p == ':')
			++p;
		if (!*p)
			break;

		sep = strchr(p, ':');
		if (!sep)
		{
			node = node->FirstChild(p);
			break;
		}

		len = size_t(sep - p);
		VERIFY(len < sizeof(seg));
		if (len >= sizeof(seg))
			len = sizeof(seg) - 1;
		CopyMemory(seg, p, len);
		seg[len] = 0;
		node = node->FirstChild(seg);
		p = sep + 1;
	}

	return node;
}

XML_NODE* CXml::NavigateToNode(LPCSTR path, int node_index)
{
	return NavigateToNode(GetLocalRoot() ? GetLocalRoot() : GetRoot(), path, node_index);
}

XML_NODE* CXml::NavigateToNodeWithAttribute(LPCSTR tag_name, LPCSTR attrib_name, LPCSTR attrib_value)
{
	XML_NODE* root = GetLocalRoot() ? GetLocalRoot() : GetRoot();
	int tabsCount = GetNodesNum(root, tag_name);

	for (int i = 0; i < tabsCount; ++i)
	{
		LPCSTR result = ReadAttrib(root, tag_name, i, attrib_name, "");
		if (result && xr_strcmp(result, attrib_value) == 0)
		{
			return NavigateToNode(root, tag_name, i);
		}
	}
	return NULL;
}


LPCSTR CXml::Read(LPCSTR path, int index, LPCSTR default_str_val)
{
	XML_NODE* node = NavigateToNode(path, index);
	LPCSTR result = Read(node, default_str_val);
	return result;
}

LPCSTR CXml::Read(XML_NODE* start_node, LPCSTR path, int index, LPCSTR default_str_val)
{
	XML_NODE* node = NavigateToNode(start_node, path, index);
	LPCSTR result = Read(node, default_str_val);
	return result;
}


LPCSTR CXml::Read(XML_NODE* node, LPCSTR default_str_val)
{
	if (node == NULL)
		return default_str_val;
	else
	{
		node = node->FirstChild();
		if (!node) return default_str_val;

		TiXmlText* text = node->ToText();
		if (text) return text->Value();
		else
			return default_str_val;
	}
}

int CXml::ReadInt(XML_NODE* node, int default_int_val)
{
	LPCSTR result_str = Read(node, NULL);

	if (result_str == NULL)
		return default_int_val;

	return atoi(result_str);
}

int CXml::ReadInt(LPCSTR path, int index, int default_int_val)
{
	LPCSTR result_str = Read(path, index, NULL);
	if (result_str == NULL)
		return default_int_val;

	return atoi(result_str);
}

int CXml::ReadInt(XML_NODE* start_node, LPCSTR path, int index, int default_int_val)
{
	LPCSTR result_str = Read(start_node, path, index, NULL);
	if (result_str == NULL)
		return default_int_val;

	return atoi(result_str);
}

float CXml::ReadFlt(LPCSTR path, int index, float default_flt_val)
{
	LPCSTR result_str = Read(path, index, NULL);
	if (result_str == NULL)
		return default_flt_val;

	return (float)atof(result_str);
}

float CXml::ReadFlt(XML_NODE* start_node, LPCSTR path, int index, float default_flt_val)
{
	LPCSTR result_str = Read(start_node, path, index, NULL);
	if (result_str == NULL)
		return default_flt_val;

	return (float)atof(result_str);
}

float CXml::ReadFlt(XML_NODE* node, float default_flt_val)
{
	LPCSTR result_str = Read(node, NULL);

	if (result_str == NULL)
		return default_flt_val;

	return (float)atof(result_str);
}

LPCSTR CXml::ReadAttrib(XML_NODE* start_node, LPCSTR path, int index,
                        LPCSTR attrib, LPCSTR default_str_val)
{
	XML_NODE* node = NavigateToNode(start_node, path, index);
	LPCSTR result = ReadAttrib(node, attrib, default_str_val);

	return result;
}


LPCSTR CXml::ReadAttrib(LPCSTR path, int index,
                        LPCSTR attrib, LPCSTR default_str_val)
{
	XML_NODE* node = NavigateToNode(path, index);
	LPCSTR result = ReadAttrib(node, attrib, default_str_val);
	return result;
}

LPCSTR CXml::ReadAttrib(XML_NODE* node, LPCSTR attrib, LPCSTR default_str_val)
{
	if (node == NULL)
		return default_str_val;
	else
	{
		/*
				//обязательно делаем ref_str, а то 
				//не сможем запомнить строку и return вернет левый указатель
				shared_str result_str;
		*/
		LPCSTR result_str = NULL;
		// Кастаем ниже по иерархии

		TiXmlElement* el = node->ToElement();

		if (el)
		{
			result_str = el->Attribute(attrib);
			if (result_str)
				return result_str;
			else
				return default_str_val;
		}
		else
		{
			return default_str_val;
		}
	}
}


int CXml::ReadAttribInt(XML_NODE* node, LPCSTR attrib, int default_int_val)
{
	LPCSTR result_str = ReadAttrib(node, attrib, NULL);

	if (result_str == NULL)
		return default_int_val;

	return atoi(result_str);
}

int CXml::ReadAttribInt(LPCSTR path, int index, LPCSTR attrib, int default_int_val)
{
	LPCSTR result_str = ReadAttrib(path, index, attrib, NULL);

	if (result_str == NULL)
		return default_int_val;

	return atoi(result_str);
}


int CXml::ReadAttribInt(XML_NODE* start_node, LPCSTR path, int index, LPCSTR attrib, int default_int_val)
{
	LPCSTR result_str = ReadAttrib(start_node, path, index, attrib, NULL);

	if (result_str == NULL)
		return default_int_val;
	return atoi(result_str);
}

float CXml::ReadAttribFlt(LPCSTR path, int index, LPCSTR attrib, float default_flt_val)
{
	LPCSTR result_str = ReadAttrib(path, index, attrib, NULL);

	if (result_str == NULL)
		return default_flt_val;

	return (float)atof(result_str);
}

float CXml::ReadAttribFlt(XML_NODE* start_node, LPCSTR path, int index, LPCSTR attrib, float default_flt_val)
{
	LPCSTR result_str = ReadAttrib(start_node, path, index, attrib, NULL);

	if (result_str == NULL)
		return default_flt_val;

	return (float)atof(result_str);
}

float CXml::ReadAttribFlt(XML_NODE* node, LPCSTR attrib, float default_flt_val)
{
	LPCSTR result_str = ReadAttrib(node, attrib, NULL);

	if (result_str == NULL)
		return default_flt_val;

	return (float)atof(result_str);
}

int CXml::GetNodesNum(LPCSTR path, int index, LPCSTR tag_name)
{
	XML_NODE* node = NULL;

	XML_NODE* root = GetLocalRoot() ? GetLocalRoot() : GetRoot();
	if (path != NULL)
	{
		node = NavigateToNode(path, index);

		if (node == NULL)
			node = root;
	}
	else
		node = root;

	if (node == NULL) return 0;

	return GetNodesNum(node, tag_name);
}

int CXml::GetNodesNum(XML_NODE* node, LPCSTR tag_name)
{
	if (node == NULL) return 0;

	XML_NODE* el = NULL;

	if (!tag_name)
		el = node->FirstChild();
	else
		el = node->FirstChild(tag_name);

	int result = 0;

	while (el)
	{
		++result;
		if (!tag_name)
			el = el->NextSibling();
		else
			el = el->NextSibling(tag_name);
	}

	return result;
}

//нахождение элемнета по его атрибуту
XML_NODE* CXml::SearchForAttribute(LPCSTR path, int index, LPCSTR tag_name, LPCSTR attrib, LPCSTR attrib_value_pattern)
{
	XML_NODE* start_node = NavigateToNode(path, index);
	XML_NODE* result = SearchForAttribute(start_node, tag_name, attrib, attrib_value_pattern);
	return result;
}

XML_NODE* CXml::SearchForAttribute(XML_NODE* start_node, LPCSTR tag_name, LPCSTR attrib, LPCSTR attrib_value_pattern)
{
	while (start_node)
	{
		TiXmlElement* el = start_node->ToElement();
		if (el)
		{
			LPCSTR attribStr = el->Attribute(attrib);
			LPCSTR valueStr = el->Value();

			if (attribStr && 0 == xr_strcmp(attribStr, attrib_value_pattern) &&
				valueStr && 0 == xr_strcmp(valueStr, tag_name))
			{
				return el;
			}
		}

		XML_NODE* newEl = start_node->FirstChild(tag_name);
		newEl = SearchForAttribute(newEl, tag_name, attrib, attrib_value_pattern);
		if (newEl)
			return newEl;

		start_node = start_node->NextSibling(tag_name);
	}
	return NULL;
}

#ifdef DEBUG // debug & mixed

LPCSTR CXml::CheckUniqueAttrib (XML_NODE* start_node, LPCSTR tag_name, LPCSTR attrib_name)
{
	m_AttribValues.clear_not_free	();

	int tags_num					= GetNodesNum(start_node, tag_name);

	for(int i=0; i<tags_num; i++)
	{
		LPCSTR attrib				= ReadAttrib(start_node, tag_name, i, attrib_name, NULL);
		
		xr_vector<shared_str>::iterator it = std::find(m_AttribValues.begin(), m_AttribValues.end(), attrib);

		 if(m_AttribValues.end() != it) 
			 return	attrib;
		 
		 m_AttribValues.push_back	(attrib);
	}
	return NULL;
}
#endif

//BOOL APIENTRY DllMain( HANDLE hModule,
BOOL DllMainIgnore3(HANDLE hModule,
                    u32 ul_reason_for_call,
                    LPVOID lpReserved
)
{
	switch (ul_reason_for_call)
	{
	case DLL_PROCESS_ATTACH:
		{
			break;
		}
	case DLL_PROCESS_DETACH:
		break;
	}
	return TRUE;
}
