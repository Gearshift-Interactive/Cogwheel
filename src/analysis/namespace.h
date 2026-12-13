#pragma once

#include "nob_util.h"

#include "var_info.h"

typedef struct Cog_Namespace {
	Cog_TokenPosition name;
	struct Cog_Namespace *parent;
	NOBU_DA(struct Cog_Namespace *) children;
	NOBU_DA(Cog_VarInfo) items;
	NOBU_DA(Cog_AliasInfo) aliases;
	NOBU_DA(Cog_ImportInfo) publicImports;
} Cog_Namespace;

Cog_Namespace *Cog_Namespace_make(Cog_TokenPosition name, Cog_Namespace *parent);
void Cog_Namespace_addChild(Cog_Namespace *, Cog_Namespace *child);
void Cog_Namespace_addItem(Cog_Namespace *, Cog_VarInfo item);
void Cog_Namespace_addAlias(Cog_Namespace *, Cog_AliasInfo alias);
void Cog_Namespace_printImpl(const Cog_Namespace *, size_t indent);
void Cog_Namespace_print(const Cog_Namespace *);
// returns the namespace with the given item found
Cog_Namespace *Cog_Namespace_searchItem(Cog_Namespace *, Cog_TokenPosition itemName);
// returns the namespace with the given alias found
Cog_Namespace *Cog_Namespace_searchAlias(Cog_Namespace *, Cog_TokenPosition aliasName);
// returns the found child namespace
Cog_Namespace *Cog_Namespace_searchChild(Cog_Namespace *, Cog_TokenPosition childName, bool visitParents);
// tells if a given namespace (second arg) is a child somewhere down the tree of the
// given parent namespace (first arg)
bool Cog_Namespace_isChildSomewhere(Cog_Namespace *parent, Cog_Namespace *child);
Cog_VarInfo *Cog_Namespace_searchItemData(Cog_Namespace *, Cog_TokenPosition itemName);
Cog_AliasInfo *Cog_Namespace_searchAliasData(Cog_Namespace *, Cog_TokenPosition aliasName);
void Cog_Namespace_free(Cog_Namespace *);
