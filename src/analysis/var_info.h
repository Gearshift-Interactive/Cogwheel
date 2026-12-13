#pragma once

#include "type.h"
#include "lexing/token.h"

typedef struct {
	Cog_TokenPosition name;
	const Cog_Type *type;
	bool mutable;
} Cog_VarInfo;

typedef struct {
	const Cog_TokenPosition *name;
	Cog_Type *type;
} Cog_AliasInfo;

struct Cog_Namespace;

typedef enum {
	COG_IMPORT_NAMESPACE,
	COG_IMPORT_VALUE,
	COG_IMPORT_ALIAS,
} Cog_ImportKind;

typedef struct {
	Cog_TokenPosition name;
	Cog_TokenPosition qualified;
	struct Cog_Namespace *namespace;
	Cog_Type *type;
	Cog_ImportKind kind;
	bool isAlias;
} Cog_ImportInfo;
