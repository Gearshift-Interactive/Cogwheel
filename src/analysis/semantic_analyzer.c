#include "semantic_analyzer.h"
#include "error.h"
#include "bank.h"
#include "var_info.h"
#include "block_context.h"
#include "scope_info.h"
#include "namespace.h"

typedef struct {
	Cog_ScopeInfo *scope;
	Cog_BlockContext *blockContext;
	Cog_Namespace *namespace;
	Cog_Type *functionRetType;
	Cog_Node *functionBody;
	bool inFunction;
} Context;

static bool isNodeFinal(Cog_Node *node)
{
	bool foundFinal = false;
	switch (node->type)
	{
	case COG_NODE_NUMBER_LIT:
	case COG_NODE_UNUMBER_LIT:
	case COG_NODE_UNIVERSAL_NUMBER_LIT:
	case COG_NODE_FNUMBER_LIT:
	case COG_NODE_SYMBOL:
	case COG_NODE_INFIX:
	case COG_NODE_NEGATION:
	case COG_NODE_CAST:
	case COG_NODE_VAR_DECL:
	case COG_NODE_TRUE_:
	case COG_NODE_FALSE_:
	case COG_NODE_NOT:
	case COG_NODE_NEW:
	case COG_NODE_SUBSCRIPT:
	case COG_NODE_SIZEOF:
	case COG_NODE_NULL:
	case COG_NODE_UNWRAP:
	case COG_NODE_CHECK:
	case COG_NODE_TUPLE:
	case COG_NODE_PARAMETER:
	case COG_NODE_CALL:
	case COG_NODE_ALIAS:
	case COG_NODE_CHAR:
	case COG_NODE_STRING:
	case COG_NODE_REALLOC:
	case COG_NODE_TOSTRING:
	case COG_NODE_PUBLIC:
	case COG_NODE_IMPORT:
	case COG_NODE_NAMESPACE:
		return false;
	case COG_NODE_EXIT:
	case COG_NODE_RETURN:
	case COG_NODE_YIELD:
	case COG_NODE_BREAK:
		return true;
	case COG_NODE_SCOPE:
		return isNodeFinal(node->scope.child);
	case COG_NODE_IF:
		if (node->ifelse.falsy)
			return isNodeFinal(node->ifelse.falsy);
		return false;
	case COG_NODE_WHILE:
		if (node->whileLoop.elseBlock)
			return isNodeFinal(node->whileLoop.elseBlock);
		return false;
	case COG_NODE_BLOCK:
		da_foreach(Cog_Node*, child, &node->block)
			if (foundFinal)
				(*child)->unreachable = true;
			else
				foundFinal = isNodeFinal(*child);
		return foundFinal;
	}
	return false;
}
static bool checkAssignable(Cog_Node *node)
{
	switch (node->type)
	{
		case COG_NODE_SYMBOL:    return true;
		case COG_NODE_SUBSCRIPT: return checkAssignable(node->subscript.value);
		default:                 return false;
	}
}
static bool checkMutable(Cog_Node *node)
{
	switch (node->type)
	{
		case COG_NODE_SYMBOL:    return node->symbol.isMutable;
		case COG_NODE_SUBSCRIPT: return checkMutable(node->subscript.value);
		default:                 return true;
	}
}
static void analyze(Cog_Node **node, Context context);
static void analyzeImpl(Cog_Node *node, Context context);
static void analyzeImport(Cog_Node *node, Context context, bool public);
static Cog_Node *analyzeScopeExt(Cog_Node *node, Context context)
{
	Cog_Node *result = Cog_Node_make(node->pos);
	result->type = COG_NODE_SCOPE;
	result->scope.child = node;
	analyzeImpl(result->scope.child, context);
	result->scope.size = context.scope->vars.count;
	result->retType = result->scope.child->retType;
	return result;
}
static Cog_Node *analyzeScopeFunc(Cog_Node *node, Context context)
{
	Cog_Node *result = Cog_Node_make(node->pos);
	result->type = COG_NODE_SCOPE;
	result->scope.child = node;
	analyze(&result->scope.child, context);
	result->scope.size = context.scope->vars.count;
	result->retType = result->scope.child->retType;
	return result;
}
static Cog_Node *analyzeScope(Cog_Node *node, Context context)
{
	Cog_ScopeInfo *scope = Cog_ScopeInfo_make();
	scope->parent = context.scope;
	context.scope = scope;
	Cog_Node *result = analyzeScopeExt(node, context);
	Cog_ScopeInfo_free(scope);
	free(scope);
	return result;
}
typedef struct {
	Cog_TokenPosition *items;
	size_t count, capacity;
} Cog_TokenPositionList;
typedef struct {
	Cog_Namespace **items;
	size_t count, capacity;
} Cog_NamespaceList;

static bool isNamespaceAccessible(Context context, Cog_Namespace *namespace)
{
	for (Cog_Namespace *current = context.namespace; current; current = current->parent)
		if (current == namespace)
			return true;
	return Cog_ScopeInfo_isImported(context.scope, namespace);
}
static Cog_Namespace *searchAccessibleNamespace(
	Cog_ScopeInfo *scope,
	Cog_Namespace *currentNamespace,
	Cog_TokenPosition name,
	bool visitParents
) {
	Cog_Namespace *result = Cog_Namespace_searchChild(currentNamespace, name, visitParents);
	if (result || !visitParents)
		return result;
	for (const Cog_ScopeInfo *current = scope; current; current = current->parent)
		nob_da_foreach(Cog_ImportInfo, import, &current->imports)
		{
			if (import->kind != COG_IMPORT_NAMESPACE)
				continue;
			if (Cog_TokenPosition_eq(&import->name, &name))
				return import->namespace;
			if (import->isAlias)
				continue;
			Cog_Namespace *child = Cog_Namespace_searchChild(import->namespace, name, false);
			if (child)
				return child;
		}
	return NULL;
}
static bool collectAliasTypeSegments(Cog_Type *type, Cog_TokenPositionList *segments)
{
	if (type->kind == COG_TYPE_ALIAS)
	{
		da_append(segments, type->alias.name.pos);
		return true;
	}
	if (type->kind == COG_TYPE_NAMESPACE)
		return collectAliasTypeSegments(type->namespace.left, segments)
			&& collectAliasTypeSegments(type->namespace.right, segments);
	return false;
}
static void resolveAliasNamespace(Context context, Cog_Type **type)
{
	Cog_TokenPositionList segments = {0};
	if (!collectAliasTypeSegments(*type, &segments) || segments.count < 2)
	{
		if (segments.count)
			Cog_comptimeMessage(COG_MESSAGE_ERRORN, segments.items[0],
				"Invalid type namespace");
		*type = &COG_TYPE_VOID_OBJ;
		goto cleanup;
	}
	Cog_Namespace *current =
		searchAccessibleNamespace(context.scope, context.namespace,
			segments.items[0], true);
	if (!current)
	{
		Cog_comptimeMessage(COG_MESSAGE_ERRORN, segments.items[0],
			"Unknown type");
		*type = &COG_TYPE_VOID_OBJ;
		goto cleanup;
	}
	for (size_t i = 1; i + 1 < segments.count; i++)
	{
		current = Cog_Namespace_searchChild(current, segments.items[i], false);
		if (!current)
		{
			Cog_comptimeMessage(COG_MESSAGE_ERRORN, segments.items[i],
				"Unknown namespace");
			*type = &COG_TYPE_VOID_OBJ;
			goto cleanup;
		}
	}
	if (!isNamespaceAccessible(context, current))
	{
		Cog_comptimeMessage(COG_MESSAGE_ERRORN, segments.items[0],
			"Undefined namespace");
		*type = &COG_TYPE_VOID_OBJ;
		goto cleanup;
	}
	Cog_AliasInfo *alias =
		Cog_Namespace_searchAliasData(current, segments.items[segments.count - 1]);
	if (!alias)
	{
		Cog_comptimeMessage(COG_MESSAGE_ERRORN,
			segments.items[segments.count - 1], "Unknown type");
		*type = &COG_TYPE_VOID_OBJ;
		goto cleanup;
	}
	*type = alias->type;
cleanup:
	if (segments.items)
		free(segments.items);
}
static void resolveAlias(Context context, Cog_Type **type)
{
	switch ((*type)->kind)
	{
		case COG_TYPE_ARRAY:
			resolveAlias(context, &(*type)->array.underlying);
			break;
		case COG_TYPE_OPTION:
			resolveAlias(context, &(*type)->option.underlying);
			break;
		case COG_TYPE_FUNCTION:
			resolveAlias(context, &(*type)->function.retType);
			if ((*type)->function.varArgItem)
				resolveAlias(context, &(*type)->function.varArgItem->type);
			da_foreach(Cog_ArgInfo, arg, &(*type)->function.args)
				resolveAlias(context, &arg->type);
			break;
		case COG_TYPE_ALIAS:
		{
			Cog_TokenPosition name = (*type)->alias.name.pos;
			if (Cog_ScopeInfo_aliasExists(context.scope, &name))
			{
				*type = Cog_ScopeInfo_getAliasType(context.scope, &name);
				break;
			}
			Cog_ImportInfo *import =
				Cog_ScopeInfo_findImport(context.scope, &name, COG_IMPORT_ALIAS);
			if (import)
			{
				*type = import->type;
				break;
			}
			Cog_Namespace *found = Cog_Namespace_searchAlias(context.namespace, name);
			if (!found)
			{
				Cog_comptimeMessage(COG_MESSAGE_ERRORN, name,
					"Unknown type");
				*type = &COG_TYPE_VOID_OBJ;
				break;
			}
			*type = Cog_Namespace_searchAliasData(found, name)->type;
			break;
		}
		case COG_TYPE_NAMESPACE:
			resolveAliasNamespace(context, type);
			break;
		case COG_TYPE_UNKNOWN:
#define COG_X(NAME, LITERAL) case COG_TYPE_##NAME:
	COG_TYPE_KINDS
#undef COG_X
			{}
	}
}
static bool isUniversalType(const Cog_Node *node)
{
	return node->retType == &COG_TYPE_UNIVERSAL_OBJ;
}
static Cog_Type *unwrapExpected(Cog_Type *expected)
{
	while (expected && expected->kind == COG_TYPE_OPTION)
		expected = expected->option.underlying;
	return expected;
}
static void specializeUniversalLiteral(Cog_Node *node, Cog_Type *expected)
{
	uint64_t value = node->universalLit.value;
	if (expected == &COG_TYPE_INT_OBJ)
	{
		if (value > INT64_MAX)
			Cog_comptimeMessage(COG_MESSAGE_ERRORN, node->pos,
				"Integer literal doesn't fit in int");
		node->type = COG_NODE_NUMBER_LIT;
		node->numLit.value = (int64_t)value;
		node->retType = &COG_TYPE_INT_OBJ;
		return;
	}
	if (expected == &COG_TYPE_UINT_OBJ)
	{
		node->type = COG_NODE_UNUMBER_LIT;
		node->unumLit.value = value;
		node->retType = &COG_TYPE_UINT_OBJ;
		return;
	}
	Cog_comptimeMessage(COG_MESSAGE_ERRORN, node->pos,
		"Untyped integer literal can't be used as %s",
		Cog_Type_toString(expected));
}
static void specializeNode(Context context, Cog_Node *node, Cog_Type *expected)
{
	if (!node || !expected)
		return;
	expected = unwrapExpected(expected);
	if (expected->kind == COG_TYPE_UNIVERSAL)
		return;
	if (node->type == COG_NODE_UNIVERSAL_NUMBER_LIT)
	{
		specializeUniversalLiteral(node, expected);
		return;
	}
	if (
		node->type == COG_NODE_NEW &&
		expected->kind == COG_TYPE_ARRAY
	) {
		Cog_Type *itemType = unwrapExpected(expected->array.underlying);
		node->new.type = expected->array.underlying;
		if (node->new.kind == COG_NEW_ARRAY)
			da_foreach(Cog_Node*, item, &node->new.arrayItems)
				if ((*item)->retType != &COG_TYPE_NULL_OBJ)
					specializeNode(context, *item, itemType);
		if (node->new.kind == COG_NEW_ARRAY_PLACEHOLDER)
			specializeNode(context, node->new.arrayPlaceholder.placeholderValue, itemType);
		if (node->retType && node->retType->kind == COG_TYPE_ARRAY)
			node->retType->array.underlying = expected->array.underlying;
		else
			node->retType = expected;
		return;
	}
	if (
		node->type == COG_NODE_INFIX &&
		node->infix.type == COG_INFIX_FUNC &&
		!node->infix.funcBlock &&
		!node->infix.funcRetType &&
		expected->kind == COG_TYPE_FUNCTION
	) {
		specializeNode(context, node->infix.right, expected->function.retType);
		if (node->retType && node->retType->kind == COG_TYPE_FUNCTION)
			node->retType->function.retType = node->infix.right->retType;
		return;
	}
	if (!isUniversalType(node))
		return;
	switch (node->type)
	{
	case COG_NODE_INFIX:
		if (node->infix.type == COG_INFIX_ASSIGN)
		{
			specializeNode(context, node->infix.right, node->infix.left->retType);
			node->retType = node->infix.right->retType;
		}
		else if (
			node->infix.type == COG_INFIX_ADD ||
			node->infix.type == COG_INFIX_SUB ||
			node->infix.type == COG_INFIX_DIV ||
			node->infix.type == COG_INFIX_MUL ||
			node->infix.type == COG_INFIX_POW
		) {
			specializeNode(context, node->infix.left, expected);
			specializeNode(context, node->infix.right, expected);
			node->retType = expected;
		}
		break;
	case COG_NODE_NEGATION:
		if (expected == &COG_TYPE_UINT_OBJ)
		{
			Cog_comptimeMessage(COG_MESSAGE_ERRORN, node->pos,
				"Can't negate an unsigned integer");
			break;
		}
		specializeNode(context, node->negation.value, expected);
		node->retType = expected;
		break;
	case COG_NODE_IF:
		specializeNode(context, node->ifelse.truthy, expected);
		specializeNode(context, node->ifelse.falsy, expected);
		node->retType = expected;
		break;
	case COG_NODE_SCOPE:
		specializeNode(context, node->scope.child, expected);
		node->retType = expected;
		break;
	case COG_NODE_BLOCK:
		da_foreach(Cog_Node*, child, &node->block)
			if ((*child)->type == COG_NODE_YIELD || isUniversalType(*child))
				specializeNode(context, *child, expected);
		node->retType = expected;
		break;
	case COG_NODE_YIELD:
		specializeNode(context, node->exit.value, expected);
		node->retType = expected;
		break;
	case COG_NODE_UNWRAP:
		if (
			node->unwrap.value->retType &&
			node->unwrap.value->retType->kind == COG_TYPE_OPTION &&
			node->unwrap.value->retType->option.underlying == &COG_TYPE_UNIVERSAL_OBJ
		)
			node->unwrap.value->retType->option.underlying = expected;
		node->retType = expected;
		break;
	default:
		break;
	}
}
static void defaultUniversal(Context context, Cog_Node *node)
{
	if (!node)
		return;
	if (node->type == COG_NODE_UNIVERSAL_NUMBER_LIT)
	{
		if (node->universalLit.value <= INT64_MAX)
			specializeUniversalLiteral(node, &COG_TYPE_INT_OBJ);
		else
			specializeUniversalLiteral(node, &COG_TYPE_UINT_OBJ);
		return;
	}
	if (
		node->type == COG_NODE_NEW &&
		node->retType &&
		node->retType->kind == COG_TYPE_ARRAY
	) {
		Cog_Type *elementType = node->retType->array.underlying;
		Cog_Type *itemType = NULL;
		if (elementType == &COG_TYPE_UNIVERSAL_OBJ)
		{
			itemType = &COG_TYPE_INT_OBJ;
			node->new.type = itemType;
			node->retType->array.underlying = itemType;
		}
		else if (
			elementType->kind == COG_TYPE_OPTION &&
			elementType->option.underlying == &COG_TYPE_UNIVERSAL_OBJ
		) {
			elementType->option.underlying = &COG_TYPE_INT_OBJ;
			itemType = &COG_TYPE_INT_OBJ;
		}
		else if (
			elementType->kind == COG_TYPE_OPTION &&
			(elementType->option.underlying == &COG_TYPE_INT_OBJ ||
			 elementType->option.underlying == &COG_TYPE_UINT_OBJ)
		)
			itemType = elementType->option.underlying;
		if (itemType)
		{
			if (node->new.kind == COG_NEW_ARRAY)
				da_foreach(Cog_Node*, item, &node->new.arrayItems)
					if ((*item)->retType != &COG_TYPE_NULL_OBJ)
						specializeNode(context, *item, itemType);
			if (node->new.kind == COG_NEW_ARRAY_PLACEHOLDER)
				specializeNode(context, node->new.arrayPlaceholder.placeholderValue, itemType);
			return;
		}
	}
	if (
		node->type == COG_NODE_INFIX &&
		node->infix.type == COG_INFIX_FUNC &&
		!node->infix.funcBlock &&
		!node->infix.funcRetType
	) {
		defaultUniversal(context, node->infix.right);
		if (node->retType && node->retType->kind == COG_TYPE_FUNCTION)
			node->retType->function.retType = node->infix.right->retType;
		return;
	}
	if (!isUniversalType(node))
		return;
	switch (node->type)
	{
	case COG_NODE_INFIX:
		if (node->infix.type == COG_INFIX_ASSIGN)
		{
			defaultUniversal(context, node->infix.right);
			node->retType = node->infix.right->retType;
		}
		else if (
			node->infix.type == COG_INFIX_EQ ||
			node->infix.type == COG_INFIX_NEQ ||
			node->infix.type == COG_INFIX_GT ||
			node->infix.type == COG_INFIX_LT ||
			node->infix.type == COG_INFIX_EGT ||
			node->infix.type == COG_INFIX_ELT
		) {
			defaultUniversal(context, node->infix.left);
			defaultUniversal(context, node->infix.right);
			node->retType = &COG_TYPE_BOOL_OBJ;
		}
		else
		{
			specializeNode(context, node->infix.left, &COG_TYPE_INT_OBJ);
			specializeNode(context, node->infix.right, &COG_TYPE_INT_OBJ);
			node->retType = &COG_TYPE_INT_OBJ;
		}
		break;
	case COG_NODE_NEGATION:
		specializeNode(context, node->negation.value, &COG_TYPE_INT_OBJ);
		node->retType = &COG_TYPE_INT_OBJ;
		break;
	case COG_NODE_IF:
		specializeNode(context, node->ifelse.truthy, &COG_TYPE_INT_OBJ);
		if (node->ifelse.falsy)
			specializeNode(context, node->ifelse.falsy, &COG_TYPE_INT_OBJ);
		node->retType = &COG_TYPE_INT_OBJ;
		break;
	case COG_NODE_SCOPE:
		defaultUniversal(context, node->scope.child);
		node->retType = node->scope.child->retType;
		break;
	case COG_NODE_BLOCK:
		da_foreach(Cog_Node*, child, &node->block)
			defaultUniversal(context, *child);
		node->retType = &COG_TYPE_INT_OBJ;
		break;
	case COG_NODE_YIELD:
		defaultUniversal(context, node->exit.value);
		node->retType = node->exit.value->retType;
		break;
	default:
		break;
	}
}
static void appendNamespaces(Nob_String_Builder *sb, Cog_Namespace *namespace)
{
	if (namespace->parent && namespace->parent->parent)
		appendNamespaces(sb, namespace->parent);
	nob_sb_appendf(sb, "%.*s::",
		(int)namespace->name.length,
		namespace->name.origin + namespace->name.start
	);
}
static Cog_TokenPosition qualifiedName(Cog_Namespace *namespace, Cog_TokenPosition name)
{
	Nob_String_Builder sb = {0};
	appendNamespaces(&sb, namespace);
	nob_sb_append_buf(&sb, name.origin + name.start, name.length);
	nob_sb_append_null(&sb);
	Cog_Bank_handOff(sb.items);
	return Cog_TokenPosition_fromString(sb.items);
}
static Cog_ImportInfo *findPublicValue(Cog_Namespace *namespace, Cog_TokenPosition name)
{
	nob_da_foreach(Cog_ImportInfo, import, &namespace->publicImports)
		if (import->kind == COG_IMPORT_VALUE &&
			Cog_TokenPosition_eq(&import->name, &name))
			return import;
	return NULL;
}
static bool hasImportInfo(Cog_ScopeInfo *scope, Cog_ImportInfo *needle)
{
	nob_da_foreach(Cog_ImportInfo, import, &scope->imports)
	{
		if (import->kind != needle->kind)
			continue;
		if (!Cog_TokenPosition_eq(&import->name, &needle->name))
			continue;
		if (import->namespace != needle->namespace)
			continue;
		if (needle->kind == COG_IMPORT_VALUE &&
			!Cog_TokenPosition_eq(&import->qualified, &needle->qualified))
			continue;
		return true;
	}
	return false;
}
static void addPublicImport(Cog_Namespace *namespace, Cog_ImportInfo import)
{
	nob_da_foreach(Cog_ImportInfo, current, &namespace->publicImports)
	{
		if (current->kind != import.kind)
			continue;
		if (!Cog_TokenPosition_eq(&current->name, &import.name))
			continue;
		if (current->namespace != import.namespace)
			continue;
		if (import.kind == COG_IMPORT_VALUE &&
			!Cog_TokenPosition_eq(&current->qualified, &import.qualified))
			continue;
		return;
	}
	nob_da_append(&namespace->publicImports, import);
}
static void analyzeVarDecl(Cog_Node *node, Context context, bool public)
{
	Cog_ScopeInfo *scope = context.scope;
	analyze(&node->var_decl.value, context);
	node->retType = node->var_decl.value->retType;
	if (node->var_decl.type)
	{
		resolveAlias(context, &node->var_decl.type);
		specializeNode(context, node->var_decl.value, node->var_decl.type);
	}
	else
	{
		defaultUniversal(context, node->var_decl.value);
		node->var_decl.type = node->var_decl.value->retType;
	}
	node->retType = node->var_decl.value->retType;
	if (!Cog_Type_areCompatible(node->var_decl.type, node->var_decl.value->retType))
		Cog_comptimeMessage(COG_MESSAGE_ERRORN, node->var_decl.value->pos,
			"Can't assign a value of type \"%s\" to a variable of type \"%s\"",
			Cog_Type_toString(node->var_decl.value->retType),
			Cog_Type_toString(node->var_decl.type)
		);
	if (public && Cog_Namespace_searchItemData(context.namespace, node->var_decl.name.pos))
		Cog_comptimeMessage(COG_MESSAGE_ERRORN, node->var_decl.name.pos,
			"Public variable is already declared");
	else if (Cog_ScopeInfo_isVarPresentShallow(scope, &node->var_decl.name.pos))
		Cog_comptimeMessage(COG_MESSAGE_ERRORN, node->var_decl.name.pos,
			"Variable is already declared");
	// printf("%s\n", Cog_Type_toString(node->var_decl.type));
	Cog_VarInfo varInfo = {
		.name = node->var_decl.name.pos,
		.type = node->var_decl.type,
		.mutable = node->var_decl.isMutable,
	};
	if (public)
	{
		Cog_Namespace_addItem(context.namespace, varInfo);
		Cog_TokenPosition oldName = node->var_decl.name.pos;
		Nob_String_Builder sb = {0};
		appendNamespaces(&sb, context.namespace);
		nob_sb_appendf(&sb, "%.*s", (int)oldName.length, oldName.origin + oldName.start);
		nob_sb_append_null(&sb);
		Cog_Bank_handOff(sb.items);
		varInfo.name = node->var_decl.name.pos = Cog_TokenPosition_fromString(sb.items);
	}
	Cog_ScopeInfo_declare(scope, varInfo, public);
	node->var_decl.scopeIndex = Cog_ScopeInfo_getVarIndex(scope, &node->var_decl.name.pos);
	node->var_decl.scopeDepth = Cog_ScopeInfo_getVarDepth(scope, &node->var_decl.name.pos);
	if (
		node->var_decl.isMutable &&
		!checkMutable(node->var_decl.value) &&
		Cog_Type_isRef(node->var_decl.value->retType)
	) Cog_comptimeMessage(COG_MESSAGE_ERRORN, node->var_decl.value->pos,
		"Can't assign a refference value of an immutable variable to a mutable variable");
}
static void analyzeAlias(Cog_Node *node, Context context, bool public)
{
	if (public)
	{
		if (Cog_Namespace_searchAliasData(context.namespace, node->alias.name.pos))
		{
			Cog_comptimeMessage(COG_MESSAGE_ERRORN, node->alias.name.pos,
				"Alias %s already exists",
				Cog_TokenPosition_toString(&node->alias.name.pos));
			return;
		}
	}
	else if (Cog_ScopeInfo_aliasExists(context.scope, &node->alias.name.pos))
	{
		Cog_comptimeMessage(COG_MESSAGE_ERRORN, node->alias.name.pos,
			"Alias %s already exists",
			Cog_TokenPosition_toString(&node->alias.name.pos));
		return;
	}
	resolveAlias(context, &node->alias.type);
	if (public)
		Cog_Namespace_addAlias(context.namespace, (Cog_AliasInfo){
			.name = &node->alias.name.pos,
			.type = node->alias.type,
		});
	else
		Cog_ScopeInfo_declareAlias(context.scope, &node->alias.name.pos, node->alias.type);
	node->unreachable = true;
	node->retType = &COG_TYPE_VOID_OBJ;
}
static Cog_Node *analyzePublic(Cog_Node *node, Context context)
{
	if (!(
		node->public.value->type == COG_NODE_VAR_DECL ||
		node->public.value->type == COG_NODE_ALIAS ||
		node->public.value->type == COG_NODE_IMPORT
	)) {
		Cog_comptimeMessage(COG_MESSAGE_ERRORN, node->public.value->pos,
			"This can't be public");
		goto result;
	}
	if (node->public.value->type == COG_NODE_VAR_DECL)
		analyzeVarDecl(node->public.value, context, true);
	else if (node->public.value->type == COG_NODE_ALIAS)
		analyzeAlias(node->public.value, context, true);
	else if (node->public.value->type == COG_NODE_IMPORT)
		analyzeImport(node->public.value, context, true);
result:
	do {
		Cog_Node *result = node->public.value;
		free(node);
		return result;
	} while (0);
}
static void analyzeBlock(Cog_Node *node, Context context)
{
	bool isFunctionBody = context.functionBody == node;
	if (node->block.type == COG_BLOCK_REGULAR)
	{
		Cog_BlockContext childBlockContext = (Cog_BlockContext){
			.type = CONT_BLOCK,
			.parent = context.blockContext,
			.isFunctionBody = isFunctionBody,
		};
		Context childContext = context;
		childContext.blockContext = &childBlockContext;
		da_foreach(Cog_Node*, child, &node->block)
			analyze(child, childContext);
		if (childBlockContext.block.retType)
			node->retType = childBlockContext.block.retType;
		else
			node->retType = &COG_TYPE_VOID_OBJ;
	}
	else
	{
		da_foreach(Cog_Node*, child, &node->block)
			analyze(child, context);
		node->retType = &COG_TYPE_VOID_OBJ;
	}
	if (
		!isFunctionBody &&
		!isNodeFinal(node) &&
		node->retType != &COG_TYPE_VOID_OBJ
	)
		Cog_comptimeMessage(COG_MESSAGE_ERRORN, node->block.posEnd,
			"Missing yield statement");
}
static void analyzeInfix(Cog_Node *node, Context context)
{
	analyze(&node->infix.left, context);
	if (node->infix.type != COG_INFIX_FUNC)
		analyze(&node->infix.right, context);
	Cog_Node *left = node->infix.left;
	Cog_Node *right = node->infix.right;
	if (node->infix.type == COG_INFIX_ASSIGN)
	{
		specializeNode(context, right, left->retType);
	}
	else if (
		node->infix.type == COG_INFIX_EQ ||
		node->infix.type == COG_INFIX_NEQ ||
		node->infix.type == COG_INFIX_GT ||
		node->infix.type == COG_INFIX_LT ||
		node->infix.type == COG_INFIX_EGT ||
		node->infix.type == COG_INFIX_ELT
	) {
		if (isUniversalType(left) && isUniversalType(right))
		{
			specializeNode(context, left, &COG_TYPE_INT_OBJ);
			specializeNode(context, right, &COG_TYPE_INT_OBJ);
		}
		else if (isUniversalType(left))
			specializeNode(context, left, right->retType);
		else if (isUniversalType(right))
			specializeNode(context, right, left->retType);
	}
	else if (
		node->infix.type == COG_INFIX_ADD ||
		node->infix.type == COG_INFIX_SUB ||
		node->infix.type == COG_INFIX_DIV ||
		node->infix.type == COG_INFIX_POW ||
		(
			node->infix.type == COG_INFIX_MUL &&
			left->retType->kind != COG_TYPE_ARRAY
		)
	) {
		if (isUniversalType(left) && isUniversalType(right))
		{}
		else if (isUniversalType(left))
			specializeNode(context, left, right->retType);
		else if (isUniversalType(right))
			specializeNode(context, right, left->retType);
	}
	else if (
		node->infix.type == COG_INFIX_MUL &&
		left->retType->kind == COG_TYPE_ARRAY &&
		isUniversalType(right)
	)
		specializeNode(context, right, &COG_TYPE_UINT_OBJ);
	if (node->infix.type == COG_INFIX_ASSIGN)
	{
		node->retType = node->infix.right->retType;
		// printf(">>>>%s\n", Cog_Type_toString(node->infix.right->retType));
		// Cog_VarInfo *info = Cog_ScopeInfo_getInfo(scope, left->symbol.scopeIndex, left->symbol.scopeDepth);
		if (!Cog_Type_areCompatible(left->retType, right->retType))
			Cog_comptimeMessage(COG_MESSAGE_ERRORN, right->pos,
				"Can't assign a value of type \"%s\""
				" to a variable of type \"%s\"",
				Cog_Type_toString(right->retType),
				Cog_Type_toString(left->retType)
			);
		if (!checkAssignable(node->infix.left))
		{
			Cog_comptimeMessage(COG_MESSAGE_ERRORN, node->infix.left->pos,
				"Can't assign to non-variable");
			return;
		}
		if (!checkMutable(node->infix.left))
			Cog_comptimeMessage(COG_MESSAGE_ERRORN, node->pos,
				"Can't assign to immutable variable");
		if (
			checkMutable(node->infix.left) &&
			!checkMutable(node->infix.right) &&
			Cog_Type_isRef(node->infix.right->retType)
		) Cog_comptimeMessage(COG_MESSAGE_ERRORN, node->pos,
			"Can't assign a refference value of an immutable variable to a mutable variable");
	}
	else if (node->infix.type == COG_INFIX_FUNC)
	{
		if (left->type != COG_NODE_TUPLE)
		{
			Cog_comptimeMessage(COG_MESSAGE_ERRORN, left->pos,
				"Can't create a function with non-tuple args list");
			return;
		}
		Cog_BlockContext childBlockContext = {0};
		Cog_ScopeInfo *childScope = Cog_ScopeInfo_make();
		childScope->parent = context.scope;
		bool gotVarArg = false;
		da_foreach(Cog_Node*, arg, &left->tuple)
			// da_append(&node->retType->function.args, (*arg)->funcParam.type);
		{
			resolveAlias(context, &(*arg)->funcParam.type);
			if ((*arg)->funcParam.isVarArg)
			{
				if (gotVarArg)
				{
					Cog_comptimeMessage(COG_MESSAGE_ERRORN, (*arg)->pos,
						"Can't have many variadic arguments");
					return;
				}
				Cog_Type *type = calloc(1, sizeof *type);
				type->kind = COG_TYPE_ARRAY;
				type->array.underlying = (*arg)->funcParam.type;
				Cog_Bank_handOff(type);
				Cog_ScopeInfo_declare(childScope, (Cog_VarInfo){
					.name = (*arg)->funcParam.name.pos,
					.type = type,
					.mutable = (*arg)->funcParam.isMutable,
				}, false);
				gotVarArg = true;
				continue;
			}
			else
				Cog_ScopeInfo_declare(childScope, (Cog_VarInfo){
					.name = (*arg)->funcParam.name.pos,
					.type = (*arg)->funcParam.type,
					.mutable = (*arg)->funcParam.isMutable,
				}, false);
			if (gotVarArg)
			{
				Cog_comptimeMessage(COG_MESSAGE_ERRORN, (*arg)->pos,
					"Can't have any arguments after a variadic argument");
				return;
			}
		}
		Cog_Node *body = node->infix.right;
		Cog_Type *annotated = node->infix.funcRetType;
		if (annotated)
			resolveAlias(context, &annotated);
		Context childContext = context;
		childContext.scope = childScope;
		childContext.blockContext = &childBlockContext;
		if (node->infix.funcBlock)
		{
			childContext.inFunction = true;
			childContext.functionBody = body;
			childContext.functionRetType =
				annotated ? annotated : &COG_TYPE_VOID_OBJ;
		}
		else
		{
			childContext.inFunction = false;
			childContext.functionBody = NULL;
			childContext.functionRetType = NULL;
		}
		node->infix.right = analyzeScopeFunc(body, childContext);
		Cog_ScopeInfo_free(childScope);
		free(childScope);
		node->retType = calloc(1, sizeof *node->retType);
		Cog_Bank_handOff(node->retType);
		node->retType->kind = COG_TYPE_FUNCTION;
		da_foreach(Cog_Node*, arg, &left->tuple)
		{
			if ((*arg)->funcParam.isVarArg)
			{
				Cog_ArgInfo *info = calloc(1, sizeof *info);
				info->type = (*arg)->funcParam.type,
				info->isMutable = (*arg)->funcParam.isMutable,
				Cog_Bank_handOff(info);
				node->retType->function.varArgItem = info;
				continue;
			}
			Cog_ArgInfo info = {
				.type = (*arg)->funcParam.type,
				.isMutable = (*arg)->funcParam.isMutable,
			};
			da_append(&node->retType->function.args, info);
		}
		Cog_Bank_handOff(node->retType->function.args.items);
		if (node->infix.funcBlock)
		{
			if (!body->hasReturn)
				Cog_comptimeMessage(COG_MESSAGE_ERRORN, body->pos,
					"Function must contain a return statement");
			node->retType->function.retType =
				annotated ? annotated : &COG_TYPE_VOID_OBJ;
		}
		else if (annotated)
		{
			specializeNode(context, node->infix.right, annotated);
			if (!Cog_Type_areCompatible(
				annotated,
				node->infix.right->retType
			)) Cog_comptimeMessage(COG_MESSAGE_ERRORN,
				node->infix.right->pos,
				"Function return value type doesn't match with function's signature");
			node->retType->function.retType = annotated;
		}
		else
			node->retType->function.retType = node->infix.right->retType;
		// printf("%s\n", Cog_Type_toString(node->retType));
		// fflush(stdout);
	}
	else if (node->infix.type == COG_INFIX_OR || node->infix.type == COG_INFIX_AND)
	{
		if (left->retType != &COG_TYPE_BOOL_OBJ)
			Cog_comptimeMessage(COG_MESSAGE_ERRORN, left->pos,
				"Can't perform %s on non-boolean",
				Cog_InfixType_toString(&node->infix.type));
		if (right->retType != &COG_TYPE_BOOL_OBJ)
			Cog_comptimeMessage(COG_MESSAGE_ERRORN, right->pos,
				"Can't perform %s on non-boolean",
				Cog_InfixType_toString(&node->infix.type));
		if (left->retType == &COG_TYPE_BOOL_OBJ && right->retType == &COG_TYPE_BOOL_OBJ)
			node->retType = &COG_TYPE_BOOL_OBJ;
	}
	else if (
		(
			node->infix.type == COG_INFIX_EQ ||
			node->infix.type == COG_INFIX_NEQ
		) &&
		left->retType == &COG_TYPE_CHAR_OBJ &&
		right->retType == &COG_TYPE_CHAR_OBJ
	)
		node->retType = &COG_TYPE_BOOL_OBJ;
	else if (
		node->infix.type == COG_INFIX_EQ ||
		node->infix.type == COG_INFIX_GT ||
		node->infix.type == COG_INFIX_LT ||
		node->infix.type == COG_INFIX_EGT ||
		node->infix.type == COG_INFIX_ELT ||
		node->infix.type == COG_INFIX_NEQ
	) {
		if (
			left->retType != right->retType ||
			!(
				left->retType == &COG_TYPE_INT_OBJ ||
				left->retType == &COG_TYPE_UINT_OBJ ||
				left->retType == &COG_TYPE_FLOAT_OBJ
			)
		) {
			Cog_comptimeMessage(COG_MESSAGE_ERRORN, node->pos,
				"Can't perform %s on %s and %s",
				Cog_InfixType_toString(&node->infix.type),
				Cog_Type_toString(left->retType),
				Cog_Type_toString(right->retType));
			node->retType = left->retType;
			return;
		}
		node->retType = &COG_TYPE_BOOL_OBJ;
	}
	else if (
		node->infix.type == COG_INFIX_ADD &&
		left->retType->kind == COG_TYPE_ARRAY &&
		right->retType->kind == COG_TYPE_ARRAY
	) {
		if (!Cog_Type_areCompatible(
			left->retType->array.underlying, right->retType->array.underlying
		)) {
			Cog_comptimeMessage(COG_MESSAGE_ERRORN, node->pos,
				"Can't perform %s on %s and %s",
				Cog_InfixType_toString(&node->infix.type),
				Cog_Type_toString(left->retType),
				Cog_Type_toString(right->retType));
			node->retType = left->retType;
		}
		else
		{
			node->retType = Cog_Type_copy(left->retType);
			if (left->retType->array.size && right->retType->array.size)
				node->retType->array.size =
					left->retType->array.size + right->retType->array.size;
			else
				node->retType->array.size = 0;
		}
	}
	else if (
		node->infix.type == COG_INFIX_MUL &&
		left->retType->kind == COG_TYPE_ARRAY &&
		right->retType->kind == COG_TYPE_UINT
	) {
		if (left->retType->array.size)
		{
			node->retType = Cog_Type_copy(left->retType);
			node->retType->array.size = 0;
		}
		else
			node->retType = left->retType;
	}
	else if (left->retType == &COG_TYPE_INT_OBJ && right->retType == &COG_TYPE_INT_OBJ)
		node->retType = &COG_TYPE_INT_OBJ;
	else if (left->retType == &COG_TYPE_UINT_OBJ && right->retType == &COG_TYPE_UINT_OBJ)
		node->retType = &COG_TYPE_UINT_OBJ;
	else if (left->retType == &COG_TYPE_FLOAT_OBJ && right->retType == &COG_TYPE_FLOAT_OBJ)
		node->retType = &COG_TYPE_FLOAT_OBJ;
	else if (isUniversalType(left) && isUniversalType(right))
		node->retType = &COG_TYPE_UNIVERSAL_OBJ;
	else {
		Cog_comptimeMessage(COG_MESSAGE_ERRORN, node->pos,
			"Can't perform %s on %s and %s",
			Cog_InfixType_toString(&node->infix.type),
			Cog_Type_toString(left->retType),
			Cog_Type_toString(right->retType));
		node->retType = left->retType;
	}
}
static void analyzeCast(Cog_Node *node, Context context)
{
	analyze(&node->cast.value, context);
	defaultUniversal(context, node->cast.value);
	resolveAlias(context, &node->cast.target);
	if (
		node->cast.value->retType != &COG_TYPE_INT_OBJ &&
		node->cast.value->retType != &COG_TYPE_UINT_OBJ &&
		node->cast.value->retType != &COG_TYPE_FLOAT_OBJ
	)
		Cog_comptimeMessage(COG_MESSAGE_ERRORN, node->cast.value->pos,
			"Can't cast a value of type \"%s\"",
			Cog_Type_toString(node->cast.value->retType)
		);
	node->retType = node->cast.target;
	if (node->retType->kind == node->cast.value->retType->kind)
		Cog_comptimeMessage(COG_MESSAGE_WARN, node->cast.value->pos,
			"Casting %s to %s is not necessary",
			Cog_Type_toString(node->retType),
			Cog_Type_toString(node->cast.value->retType));
}
static void analyzeYield(Cog_Node *node, Context context)
{
	analyze(&node->yield.value, context);
	Cog_BlockContext *operatingBlockContext =
		Cog_BlockContext_findParent(context.blockContext, CONT_BLOCK);
	if (!operatingBlockContext)
	{
		Cog_comptimeMessage(COG_MESSAGE_ERRORN, node->pos,
			"You can't use \"yield\" in non-block context");
		return;
	}
	if (operatingBlockContext->isFunctionBody)
	{
		Cog_comptimeMessage(COG_MESSAGE_ERRORN, node->pos,
			"Use \"return\" in function bodies");
		return;
	}
	// node->retType = node->yield.value->retType;
	node->retType = &COG_TYPE_VOID_OBJ;
	if (!operatingBlockContext->block.retType)
		operatingBlockContext->block.retType = node->yield.value->retType;
	else
		if (operatingBlockContext->block.retType != node->yield.value->retType)
			Cog_comptimeMessage(COG_MESSAGE_ERRORN, node->yield.value->pos,
				"Block can't yield multiple data types at once");
}
static void analyzeReturn(Cog_Node *node, Context context)
{
	node->retType = &COG_TYPE_VOID_OBJ;
	if (!context.inFunction || !context.functionBody)
	{
		Cog_comptimeMessage(COG_MESSAGE_ERRORN, node->pos,
			"You can't use \"return\" outside a block function");
		return;
	}
	context.functionBody->hasReturn = true;
	if (!node->returnStmt.value)
	{
		if (context.functionRetType != &COG_TYPE_VOID_OBJ)
			Cog_comptimeMessage(COG_MESSAGE_ERRORN, node->pos,
				"Function must return a value of type %s",
				Cog_Type_toString(context.functionRetType));
		return;
	}
	if (context.functionRetType == &COG_TYPE_VOID_OBJ)
	{
		Cog_comptimeMessage(COG_MESSAGE_ERRORN, node->returnStmt.value->pos,
			"Can't return a value from a void function");
		return;
	}
	analyze(&node->returnStmt.value, context);
	specializeNode(context, node->returnStmt.value, context.functionRetType);
	if (!Cog_Type_areCompatible(
		context.functionRetType,
		node->returnStmt.value->retType
	)) Cog_comptimeMessage(COG_MESSAGE_ERRORN,
		node->returnStmt.value->pos,
		"Return value type %s doesn't match function return type %s",
		Cog_Type_toString(node->returnStmt.value->retType),
		Cog_Type_toString(context.functionRetType));
}
static void analyzeIf(Cog_Node *node, Context context)
{
	analyze(&node->ifelse.cond, context);
	analyze(&node->ifelse.truthy, context);
	if (node->ifelse.cond->retType != &COG_TYPE_BOOL_OBJ)
	{
		Cog_comptimeMessage(COG_MESSAGE_ERRORN, node->ifelse.cond->pos,
			"\"if\" condition can only accept boolean values");
		return;
	}
	if (!node->ifelse.falsy)
	{
		node->retType = &COG_TYPE_VOID_OBJ;
		return;
	}
	analyze(&node->ifelse.falsy, context);
	if (
		node->ifelse.truthy->retType == &COG_TYPE_NULL_OBJ ||
		node->ifelse.falsy->retType == &COG_TYPE_NULL_OBJ
	) {
		node->retType = calloc(1, sizeof *node->retType);
		node->retType->kind = COG_TYPE_OPTION;
		if (node->ifelse.truthy->retType == &COG_TYPE_NULL_OBJ)
			node->retType->option.underlying =
				node->ifelse.falsy->retType;
		else if (node->ifelse.falsy->retType == &COG_TYPE_NULL_OBJ)
			node->retType->option.underlying =
				node->ifelse.truthy->retType;
		Cog_Bank_handOff(node->retType);
		return;
	}
	if (
		node->ifelse.truthy->retType->kind == COG_TYPE_OPTION ||
		node->ifelse.falsy->retType->kind == COG_TYPE_OPTION
	) {
		if (node->ifelse.truthy->retType->kind == COG_TYPE_OPTION)
		{
			if (!Cog_Type_areCompatible(node->ifelse.falsy->retType, node->ifelse.truthy->retType->option.underlying))
				Cog_comptimeMessage(COG_MESSAGE_ERRORN, node->ifelse.truthy->pos,
					"If statement can't return multiple data types at once");
			node->retType = node->ifelse.truthy->retType;
		}
		else if (node->ifelse.falsy->retType->kind == COG_TYPE_OPTION)
		{
			if (!Cog_Type_areCompatible(node->ifelse.truthy->retType, node->ifelse.falsy->retType->option.underlying))
				Cog_comptimeMessage(COG_MESSAGE_ERRORN, node->ifelse.falsy->pos,
					"If statement can't return multiple data types at once");
			node->retType = node->ifelse.falsy->retType;
		}
		return;
	}
	if (!Cog_Type_areCompatible(node->ifelse.truthy->retType, node->ifelse.falsy->retType))
		Cog_comptimeMessage(COG_MESSAGE_ERRORN, node->ifelse.falsy->pos,
			"If statement can't return multiple data types at once");
	node->retType = node->ifelse.truthy->retType;
}
static void analyzeWhile(Cog_Node *node, Context context)
{
	analyze(&node->whileLoop.cond, context);
	if (node->whileLoop.elseBlock)
		analyze(&node->whileLoop.elseBlock, context);
	Cog_BlockContext childBlockContext = (Cog_BlockContext){
		.type = CONT_LOOP,
		.parent = context.blockContext,
	};
	Context childContext = context;
	childContext.blockContext = &childBlockContext;
	analyze(&node->whileLoop.body, childContext);
	// if (childBlockContext.loop.retType && childBlockContext.loop.retType != &COG_TYPE_VOID_OBJ)
	// {
	// 	nob_log(ERROR, "\"while\" loop doesn't support returning with values");
	// 	exit(EXIT_FAILURE);
	// }
	if (node->whileLoop.cond->retType != &COG_TYPE_BOOL_OBJ)
		Cog_comptimeMessage(COG_MESSAGE_ERRORN, node->whileLoop.cond->pos,
			"\"while\" condition can only accept boolean values");
	node->retType = &COG_TYPE_VOID_OBJ;
	if (!node->whileLoop.elseBlock)
	{
		if (childBlockContext.loop.retType)
			Cog_comptimeMessage(COG_MESSAGE_WARN, node->pos,
				"\"break\" statements with values are ignored since there are no \"else\" block");
		return;
	}
	if (
		childBlockContext.loop.retType == &COG_TYPE_NULL_OBJ ||
		node->whileLoop.elseBlock->retType == &COG_TYPE_NULL_OBJ
	) {
		node->retType = calloc(1, sizeof *node->retType);
		node->retType->kind = COG_TYPE_OPTION;
		if (childBlockContext.loop.retType == &COG_TYPE_NULL_OBJ)
			node->retType->option.underlying =
				node->whileLoop.elseBlock->retType;
		else if (node->whileLoop.elseBlock->retType == &COG_TYPE_NULL_OBJ)
			node->retType->option.underlying =
				childBlockContext.loop.retType;
		Cog_Bank_handOff(node->retType);
		return;
	}
	if (
		childBlockContext.loop.retType->kind == COG_TYPE_OPTION ||
		node->whileLoop.elseBlock->retType->kind == COG_TYPE_OPTION
	) {
		if (childBlockContext.loop.retType->kind == COG_TYPE_OPTION)
		{
			if (!Cog_Type_areCompatible(node->whileLoop.elseBlock->retType, childBlockContext.loop.retType->option.underlying))
				Cog_comptimeMessage(COG_MESSAGE_ERRORN, node->whileLoop.elseBlock->pos,
					"While loop can't return multiple data types at once");
			node->retType = childBlockContext.loop.retType;
		}
		else if (node->whileLoop.elseBlock->retType->kind == COG_TYPE_OPTION)
		{
			if (!Cog_Type_areCompatible(childBlockContext.loop.retType, node->whileLoop.elseBlock->retType->option.underlying))
				Cog_comptimeMessage(COG_MESSAGE_ERRORN, node->whileLoop.elseBlock->pos,
					"While loop can't return multiple data types at once");
			node->retType = node->whileLoop.elseBlock->retType;
		}
		return;
	}
	if (!Cog_Type_areCompatible(node->whileLoop.elseBlock->retType, childBlockContext.loop.retType))
	{
		Cog_comptimeMessage(COG_MESSAGE_ERRORN, node->pos,
			"\"while\" can't return values of multiple data types");
	}
	if (node->whileLoop.elseBlock->retType)
		node->retType = node->whileLoop.elseBlock->retType;
	else if (childBlockContext.loop.retType)
		node->retType = childBlockContext.loop.retType;
	else
		node->retType = &COG_TYPE_VOID_OBJ;
}
static void analyzeBreak(Cog_Node *node, Context context)
{
	Cog_BlockContext *operatingBlockContext =
		Cog_BlockContext_findParent(context.blockContext, CONT_LOOP);
	if (!operatingBlockContext)
	{
		Cog_comptimeMessage(COG_MESSAGE_ERRORN, node->pos,
			"You can't use \"break\" in non-loop context");
		return;
	}
	if (node->loopBreak.value)
		analyze(&node->loopBreak.value, context);
	node->retType = &COG_TYPE_VOID_OBJ;
	if (node->loopBreak.value)
	{
		if (!operatingBlockContext->block.retType && node->loopBreak.value->retType)
			operatingBlockContext->block.retType = node->loopBreak.value->retType;
		else if (operatingBlockContext->block.retType && !node->retType)
			Cog_comptimeMessage(COG_MESSAGE_ERRORN, node->pos,
				"Loop can't break with multiple data types at once");
		else if (operatingBlockContext->block.retType != node->loopBreak.value->retType)
			Cog_comptimeMessage(COG_MESSAGE_ERRORN, node->loopBreak.value->pos,
				"Loop can't break with multiple data types at once");
	}
}
static void analyzeNew(Cog_Node *node, Context context)
{
	// node->retType = node->new.type;
	// da_foreach(Cog_Node*, child, &node->new.builderArgs)
	// 	analyze(child, context);
	if (node->new.type) resolveAlias(context, &node->new.type);
	switch (node->new.kind)
	{
	case COG_NEW_EMPTY_ARRAY: {
		if (!node->new.type)
			Cog_comptimeMessage(COG_MESSAGE_ERRORN, node->pos,
				"Array item type must be provided for empty arrays");
	} break;
	case COG_NEW_ARRAY: {
		Cog_Type *activeType = node->new.type;
		Cog_Type *expectedItem = activeType ? unwrapExpected(activeType) : NULL;
		da_foreach(Cog_Node*, item, &node->new.arrayItems)
		{
			analyze(item, context);
			if (expectedItem && (*item)->retType != &COG_TYPE_NULL_OBJ)
				specializeNode(context, *item, expectedItem);
			if (!activeType)
			{
				activeType = (*item)->retType;
				continue;
			}
			if (
				activeType != &COG_TYPE_UNIVERSAL_OBJ &&
				isUniversalType(*item) &&
				(*item)->retType != &COG_TYPE_NULL_OBJ
			)
				specializeNode(context, *item, activeType);
			if ((*item)->retType == &COG_TYPE_NULL_OBJ)
			{
				if (activeType->kind == COG_TYPE_OPTION)
					continue;
				Cog_Type *underlying = activeType;
				activeType = calloc(1, sizeof *activeType);
				activeType->kind = COG_TYPE_OPTION;
				activeType->option.underlying = underlying;
				Cog_Bank_handOff(activeType);
			}
			else if ((*item)->retType->kind == COG_TYPE_OPTION && activeType->kind != COG_TYPE_OPTION)
			{
				if (!Cog_Type_areCompatible((*item)->retType->option.underlying, activeType))
				{
					Cog_comptimeMessage(COG_MESSAGE_ERRORN, (*item)->pos,
						"Incompatible type %s for %s",
						Cog_Type_toString((*item)->retType),
						Cog_Type_toString(activeType));
					break;
				}
				activeType = (*item)->retType;
			}
			else if (!Cog_Type_areCompatible(activeType, (*item)->retType))
				Cog_comptimeMessage(COG_MESSAGE_ERRORN, (*item)->pos,
					"Incompatible type %s for %s",
					Cog_Type_toString((*item)->retType),
					Cog_Type_toString(activeType));
		}
		if (
			!node->new.type &&
			activeType == &COG_TYPE_UNIVERSAL_OBJ
		) {
			Cog_Type *concreteType = NULL;
			da_foreach(Cog_Node*, item, &node->new.arrayItems)
				if ((*item)->retType != &COG_TYPE_UNIVERSAL_OBJ &&
					(*item)->retType != &COG_TYPE_NULL_OBJ)
				{
					concreteType = (*item)->retType;
					break;
				}
			if (concreteType)
			{
				da_foreach(Cog_Node*, item, &node->new.arrayItems)
					if (isUniversalType(*item))
						specializeNode(context, *item, concreteType);
				activeType = concreteType;
			}
		}
		if (!node->new.type)
			node->new.type = activeType;
	} break;
	case COG_NEW_ARRAY_PLACEHOLDER: {
		analyze(&node->new.arrayPlaceholder.itemCount, context);
		specializeNode(context, node->new.arrayPlaceholder.itemCount, &COG_TYPE_UINT_OBJ);
		analyze(&node->new.arrayPlaceholder.placeholderValue, context);
		if (!node->new.type)
		{
			node->new.type =
				node->new.arrayPlaceholder.placeholderValue->retType;
			break;
		}
		specializeNode(
			context,
			node->new.arrayPlaceholder.placeholderValue,
			unwrapExpected(node->new.type)
		);
		if (!Cog_Type_areCompatible(
			node->new.type,
			node->new.arrayPlaceholder.placeholderValue->retType
		)) Cog_comptimeMessage(COG_MESSAGE_ERRORN,
			node->new.arrayPlaceholder.placeholderValue->pos,
			"Incompatible type %s for %s",
			Cog_Type_toString(node->new.arrayPlaceholder.placeholderValue->retType),
			Cog_Type_toString(node->new.type)
		);
	} break;
	}
	node->retType = calloc(1, sizeof *node->retType);
	Cog_Bank_handOff(node->retType);
	node->retType->kind = COG_TYPE_ARRAY;
	node->retType->array.underlying = node->new.type;
	if (node->new.kind == COG_NEW_ARRAY)
		node->retType->array.size = node->new.arrayItems.count;
	if (node->new.kind == COG_NEW_ARRAY_PLACEHOLDER)
		if (node->new.arrayPlaceholder.itemCount->retType != &COG_TYPE_UINT_OBJ)
			Cog_comptimeMessage(
				COG_MESSAGE_ERRORN,
				node->new.arrayPlaceholder.itemCount->pos,
				"Array size can only be of type uint"
			);
}
static void analyzeSubscript(Cog_Node *node, Context context)
{
	analyze(&node->subscript.value, context);
	analyze(&node->subscript.index, context);
	specializeNode(context, node->subscript.index, &COG_TYPE_UINT_OBJ);
	if (node->subscript.index->retType != &COG_TYPE_UINT_OBJ)
		Cog_comptimeMessage(COG_MESSAGE_ERRORN, node->subscript.index->pos,
			"Subscript can't accept non-uint index");
	if (node->subscript.value->retType->kind != COG_TYPE_ARRAY)
	{
		Cog_comptimeMessage(COG_MESSAGE_ERRORN, node->subscript.value->pos,
			"Subscript can't index non-array value");
		node->retType = &COG_TYPE_VOID_OBJ;
		return;
	}
	node->retType = node->subscript.value->retType->array.underlying;
}
static void analyzeCall(Cog_Node *node, Context context)
{
	analyze(&node->call.function, context);
	analyze(&node->call.args, context);
	if (node->call.function->retType->kind != COG_TYPE_FUNCTION)
	{
		Cog_comptimeMessage(COG_MESSAGE_ERRORN, node->call.function->pos,
			"This variable is not a function");
		node->retType = &COG_TYPE_VOID_OBJ;
		return;
	}
	node->retType = node->call.function->retType->function.retType;
	if (node->call.function->retType->kind != COG_TYPE_FUNCTION)
		return;
	if (node->call.function->retType->function.args.count > node->call.args->tuple.count)
	{
		if (node->call.function->retType->function.varArgItem)
			Cog_comptimeMessage(COG_MESSAGE_ERRORN, node->call.args->pos,
				"Expected at minimum %zu parameters, %zu given",
				node->call.function->retType->function.args.count,
				node->call.args->tuple.count);
		else
			Cog_comptimeMessage(COG_MESSAGE_ERRORN, node->call.args->pos,
				"Expected %zu parameters, %zu given",
				node->call.function->retType->function.args.count,
				node->call.args->tuple.count);
		return;
	}
	if (node->call.function->retType->function.args.count != node->call.args->tuple.count && !node->call.function->retType->function.varArgItem)
	{
		Cog_comptimeMessage(COG_MESSAGE_ERRORN, node->call.args->pos,
			"Expected %zu parameters, %zu given",
			node->call.function->retType->function.args.count,
			node->call.args->tuple.count);
		return;
	}
	for (size_t i = 0; i < node->call.args->tuple.count; i++)
	{
		bool currentlyVarArg = i >= node->call.function->retType->function.args.count;
			// printf("currentlyVarArg = %d i = %d argc = %d\n", currentlyVarArg, i, node->call.function->retType->function.args.count);
		Cog_Type *expected = currentlyVarArg
			? node->call.function->retType->function.varArgItem->type
			: node->call.function->retType->function.args.items[i].type;
		specializeNode(context, node->call.args->tuple.items[i], expected);
		Cog_Type *got = node->call.args->tuple.items[i]->retType;
		if (!Cog_Type_areCompatible(expected, got))
		{
			if (currentlyVarArg)
				Cog_comptimeMessage(COG_MESSAGE_ERRORN, node->call.args->tuple.items[i]->pos,
					"Incompatible type for variadic argument: expected %s, got %s",
					Cog_Type_toString(expected), Cog_Type_toString(got)
				);
			else
				Cog_comptimeMessage(COG_MESSAGE_ERRORN, node->call.args->tuple.items[i]->pos,
					"Incompatible type for argument %zu: expected %s, got %s",
					i + 1, Cog_Type_toString(expected), Cog_Type_toString(got)
				);
		}
		bool expectedMut = currentlyVarArg
			? node->call.function->retType->function.varArgItem->isMutable
			: node->call.function->retType->function.args.items[i].isMutable;
		bool gotMut = checkMutable(node->call.args->tuple.items[i]);
		if (expectedMut && !gotMut && Cog_Type_isRef(got))
			Cog_comptimeMessage(COG_MESSAGE_ERRORN, node->call.args->tuple.items[i]->pos,
				"Incompatible mutability for argument %zu: can't pass an"
				" immutable reference to a mutable function argument",
				i + 1
			);
	}
}
static void analyzeRealloc(Cog_Node *node, Context context)
{
	analyze(&node->realloc.array, context);
	analyze(&node->realloc.newSize, context);
	analyze(&node->realloc.fillValue, context);
	specializeNode(context, node->realloc.newSize, &COG_TYPE_UINT_OBJ);
	if (node->realloc.array->retType->kind == COG_TYPE_ARRAY)
		specializeNode(context, node->realloc.fillValue,
			node->realloc.array->retType->array.underlying);
	node->retType = Cog_Type_copy(node->realloc.array->retType);
	if (node->realloc.array->retType->kind != COG_TYPE_ARRAY)
		Cog_comptimeMessage(COG_MESSAGE_ERRORN, node->realloc.array->pos,
			"Can't reallocate non-array value");
	else
		node->retType->array.size = 0;
	if (node->realloc.newSize->retType->kind != COG_TYPE_UINT)
		Cog_comptimeMessage(COG_MESSAGE_ERRORN, node->realloc.newSize->pos,
			"Can't reallocate an array with non-uint new size");
	if (!Cog_Type_areCompatible(
		node->realloc.array->retType->array.underlying,
		node->realloc.fillValue->retType
	)) Cog_comptimeMessage(COG_MESSAGE_ERRORN, node->realloc.newSize->pos,
		"Can't reallocate an array with incompatible fill items");
	if (!checkMutable(node->realloc.array))
		Cog_comptimeMessage(COG_MESSAGE_ERRORN, node->realloc.array->pos,
			"Can't realloc an immutable array");
}
static void analyzeNumberLit(Cog_Node *node, Context context) {
	NOB_UNUSED(context);
	node->retType = &COG_TYPE_INT_OBJ;
}
static void analyzeUniversalNumberLit(Cog_Node *node, Context context) {
	NOB_UNUSED(context);
	node->retType = &COG_TYPE_UNIVERSAL_OBJ;
}
static Cog_Node_VisitResult finalizeUniversalNode(Cog_Node *node, void *userdata)
{
	Context context = {0};
	defaultUniversal(context, node);
	return (Cog_Node_VisitResult){ COG_NODE_VISIT_CONTINUE, userdata };
}
static void analyzeUNumberLit(Cog_Node *node, Context context) {
	NOB_UNUSED(context);
	node->retType = &COG_TYPE_UINT_OBJ;
}
static void analyzeFNumberLit(Cog_Node *node, Context context) {
	NOB_UNUSED(context);
	node->retType = &COG_TYPE_FLOAT_OBJ;
}
static void analyzeSymbol(Cog_Node *node, Context context)
{
	if (!Cog_ScopeInfo_isVarPresent(context.scope, &node->symbol.token.pos))
	{
		Cog_ImportInfo *import =
			Cog_ScopeInfo_findImport(context.scope, &node->symbol.token.pos, COG_IMPORT_VALUE);
		if (import)
			node->symbol.token.pos = import->qualified;
		else
		{
			Cog_Namespace *foundIn =
				Cog_Namespace_searchItem(context.namespace, node->symbol.token.pos);
			if (!foundIn)
			{
				Cog_comptimeMessage(COG_MESSAGE_ERRORN, node->symbol.token.pos,
					"Undefined variable");
				node->retType = &COG_TYPE_VOID_OBJ;
				return;
			}
			Nob_String_Builder sb = {0};
			appendNamespaces(&sb, foundIn);
			Cog_TokenPosition oldName = node->symbol.token.pos;
			nob_sb_append_buf(&sb, oldName.origin + oldName.start, (int)oldName.length);
			nob_sb_append_null(&sb);
			Cog_Bank_handOff(sb.items);
			node->symbol.token.pos = Cog_TokenPosition_fromString(sb.items);
		}
	}
	size_t varIndex = Cog_ScopeInfo_getVarIndex(context.scope, &node->symbol.token.pos);
	size_t varDepth = Cog_ScopeInfo_getVarDepth(context.scope, &node->symbol.token.pos);
	Cog_VarInfo *varInfo = Cog_ScopeInfo_getInfo(context.scope, varIndex, varDepth);
	node->retType = (Cog_Type*)varInfo->type;
	node->symbol.scopeIndex = varIndex;
	node->symbol.scopeDepth = varDepth;
	node->symbol.isMutable = varInfo->mutable;
}
static void analyzeExit(Cog_Node *node, Context context)
{
	analyze(&node->exit.value, context);
	specializeNode(context, node->exit.value, &COG_TYPE_INT_OBJ);
	node->retType = &COG_TYPE_VOID_OBJ;
	if (node->exit.value->retType->kind != COG_TYPE_INT)
		Cog_comptimeMessage(COG_MESSAGE_ERRORN, node->exit.value->pos,
			"Can't exit with non-int value");
}
static void analyzeNegation(Cog_Node *node, Context context)
{
	NOB_UNUSED(context);
	analyze(&node->negation.value, context);
	defaultUniversal(context, node->negation.value);
	node->retType = node->negation.value->retType;
	if (node->negation.value->retType->kind != COG_TYPE_INT &&
		node->negation.value->retType->kind != COG_TYPE_FLOAT)
		Cog_comptimeMessage(COG_MESSAGE_ERRORN, node->negation.value->pos,
			"Cannot negate %s", Cog_Type_toString(node->retType));
}
static void analyzeBool(Cog_Node *node, Context context)
{
	NOB_UNUSED(context);
	node->retType = &COG_TYPE_BOOL_OBJ;
}
static void analyzeNot(Cog_Node *node, Context context)
{
	NOB_UNUSED(context);
	analyze(&node->not.value, context);
	if (node->not.value->retType != &COG_TYPE_BOOL_OBJ)
		Cog_comptimeMessage(COG_MESSAGE_ERRORN, node->not.value->pos,
			"\"not\" can only accept boolean values");
	node->retType = &COG_TYPE_BOOL_OBJ;
}
static void analyzeSizeof(Cog_Node *node, Context context)
{
	NOB_UNUSED(context);
	analyze(&node->sizeOf.value, context);
	node->retType = &COG_TYPE_UINT_OBJ;
	if (node->sizeOf.value->retType->kind != COG_TYPE_ARRAY)
		Cog_comptimeMessage(COG_MESSAGE_ERRORN, node->sizeOf.value->pos,
			"Can't get the size of non-array value");
}
static void analyzeNull(Cog_Node *node, Context context)
{
	NOB_UNUSED(context);
	node->retType = &COG_TYPE_NULL_OBJ;
}
static void analyzeUnwrap(Cog_Node *node, Context context)
{
	NOB_UNUSED(context);
	analyze(&node->unwrap.value, context);
	if (node->unwrap.value->retType->kind != COG_TYPE_OPTION)
	{
		Cog_comptimeMessage(COG_MESSAGE_ERRORN, node->unwrap.value->pos,
			"Can't unwrap non-option value");
		node->retType = &COG_TYPE_VOID_OBJ;
		return;
	}
	// node->retType = Cog_Type_copy(node->unwrap.value->retType);
	// node->retType->nullable = false;
	node->retType = node->unwrap.value->retType->option.underlying;
}
static void analyzeCheck(Cog_Node *node, Context context)
{
	analyze(&node->check.value, context);
	if (node->unwrap.value->retType->kind != COG_TYPE_OPTION)
		Cog_comptimeMessage(COG_MESSAGE_ERRORN, node->unwrap.value->pos,
			"Can't check non-option value");
	node->retType = &COG_TYPE_BOOL_OBJ;
}
static void analyzeTuple(Cog_Node *node, Context context)
{
	NOB_UNUSED(context);
	node->retType = &COG_TYPE_VOID_OBJ;
	da_foreach(Cog_Node*, child, &node->tuple)
		analyze(child, context);
}
static void analyzeParameter(Cog_Node *node, Context context)
{
	NOB_UNUSED(context);
	node->retType = &COG_TYPE_VOID_OBJ;
}
static void analyzeChar(Cog_Node *node, Context context) {
	NOB_UNUSED(context);
	node->retType = &COG_TYPE_CHAR_OBJ;
}
static void analyzeString(Cog_Node *node, Context context)
{
	NOB_UNUSED(context);
	// node->retType = calloc(1, sizeof *node->retType);
	// node->retType->kind = COG_TYPE_ARRAY;
	// node->retType->array.underlying = &COG_TYPE_CHAR_OBJ;
	// node->retType->array.size = node->stringLit.count;
	// Cog_Bank_handOff(node->retType);
	node->retType = &COG_TYPE_STRING_OBJ;
}
static void analyzeToString(Cog_Node *node, Context context)
{
	analyze(&node->toString.value, context);
	defaultUniversal(context, node->toString.value);
	node->retType = &COG_TYPE_STRING_OBJ;
	if (!(
		node->toString.value->retType->kind == COG_TYPE_INT ||
		node->toString.value->retType->kind == COG_TYPE_UINT ||
		node->toString.value->retType->kind == COG_TYPE_FLOAT ||
		node->toString.value->retType->kind == COG_TYPE_BOOL
	)) Cog_comptimeMessage(COG_MESSAGE_ERRORN, node->toString.value->pos,
		"Can't parse %s to string",
		Cog_Type_toString(node->toString.value->retType));
}
static void analyzeNamespace(Cog_Node *node, Context context)
{
	Cog_Namespace *childNamespace =
		Cog_Namespace_searchChild(context.namespace, node->namespace.name, false);
	if (!childNamespace)
	{
		childNamespace = Cog_Namespace_make(node->namespace.name, context.namespace);
		Cog_Namespace_addChild(context.namespace, childNamespace);
	}
	Context childContext = context;
	childContext.namespace = childNamespace;
	analyze(&node->namespace.value, childContext);
	node->retType = node->namespace.value->retType;
}
static Cog_Namespace *isValidNamespace
	(Cog_Node *node, Cog_ScopeInfo *scope, Cog_Namespace *currentNamespace,
	 bool isFreestanding, bool importMode)
{
	Cog_Namespace *foundNamespace;
	if (node->type == COG_NODE_SYMBOL && importMode)
	{
		foundNamespace = searchAccessibleNamespace
			(scope, currentNamespace, node->symbol.token.pos, isFreestanding);
		return foundNamespace;
	}
	if (node->infix.left->type != COG_NODE_SYMBOL)
	{
		Cog_comptimeMessage(COG_MESSAGE_ERROR, node->infix.left->pos,
			"Invalid syntax, expected a valid namespace name");
		return NULL;
	}
	foundNamespace = searchAccessibleNamespace
		(scope, currentNamespace, node->infix.left->symbol.token.pos, isFreestanding);
	if (!foundNamespace)
	{
		Cog_comptimeMessage(COG_MESSAGE_ERRORN, node->infix.left->pos,
			"Undefined namespace");
		return NULL;
	}
	if (
		node->infix.right->type == COG_NODE_INFIX &&
		node->infix.right->infix.type == COG_INFIX_NAMESPACE
	)
		return isValidNamespace(node->infix.right, scope, foundNamespace, false, importMode);
	if (node->infix.right->type != COG_NODE_SYMBOL)
	{
		Cog_comptimeMessage(COG_MESSAGE_ERROR, node->infix.right->pos,
			"Invalid syntax, expected a namespace access or"
			" a valid namespace member name");
		return NULL;
	}
	// wow
	bool itemPresent = (bool)Cog_Namespace_searchItemData
		(foundNamespace, node->infix.right->symbol.token.pos);
	if (!itemPresent)
		itemPresent = findPublicValue
			(foundNamespace, node->infix.right->symbol.token.pos) != NULL;
	if (itemPresent)
		return foundNamespace;
	if (!importMode)
	{
		Cog_comptimeMessage(COG_MESSAGE_ERROR, node->infix.right->pos,
			"Undefined variable");
		return NULL;
	}
	return searchAccessibleNamespace
		(scope, foundNamespace, node->infix.right->symbol.token.pos, isFreestanding);
}
static Cog_Token *namespaceMemberToken(Cog_Node *node)
{
	if (node->type == COG_NODE_SYMBOL)
		return &node->symbol.token;
	if (
		node->type == COG_NODE_INFIX &&
		node->infix.type == COG_INFIX_NAMESPACE
	)
		return namespaceMemberToken(node->infix.right);
	return NULL;
}
static Cog_Node *clampNamespace(Cog_Node *node, Cog_Namespace *namespace)
{
	Cog_Token *member = namespaceMemberToken(node);
	if (!member)
	{
		Cog_comptimeMessage(COG_MESSAGE_ERRORN, node->pos,
			"Invalid syntax, expected a namespace member name");
		return NULL;
	}
	Nob_String_Builder sb = {0};
	appendNamespaces(&sb, namespace);
	nob_sb_append_buf(&sb, member->pos.origin + member->pos.start, member->pos.length);
	nob_sb_append_null(&sb);
	Cog_Bank_handOff(sb.items);
	Cog_TokenPosition nodePos = node->pos;
	Cog_Node_free(node);
	Cog_Node *result = Cog_Node_make(nodePos);
	result->type = COG_NODE_SYMBOL;
	result->symbol.token = (Cog_Token){
		.type = COG_TOKEN_SYMBOL,
		.pos = Cog_TokenPosition_fromString(sb.items),
	};
	return result;
}
static void analyzeNamespaceAccess(Cog_Node **node, Context context)
{
	Cog_Namespace *namespace;
	if (!(namespace = isValidNamespace(*node, context.scope, context.namespace, true, false)))
	{
		(*node)->retType = &COG_TYPE_VOID_OBJ;
		return;
	}
	if (!isNamespaceAccessible(context, namespace))
	{
		Cog_comptimeMessage(COG_MESSAGE_ERRORN, (*node)->infix.left->pos,
			"Undefined namespace");
		(*node)->retType = &COG_TYPE_VOID_OBJ;
		return;
	}
	Cog_Node *result = clampNamespace(*node, namespace);
	if (!result)
	{
		(*node)->retType = &COG_TYPE_VOID_OBJ;
		return;
	}
	*node = result;
	analyze(node, context);
}
static Cog_Namespace *resolveImportPath(Context context, Cog_ImportPath *path, size_t count)
{
	if (!count)
		return NULL;
	Cog_Namespace *current =
		searchAccessibleNamespace(context.scope, context.namespace, path->items[0], true);
	if (!current)
		return NULL;
	for (size_t i = 1; i < count; i++)
	{
		current = Cog_Namespace_searchChild(current, path->items[i], false);
		if (!current)
			return NULL;
	}
	return current;
}
static void importNamespace(Context context, Cog_Namespace *namespace)
{
	nob_da_foreach(Cog_ImportInfo, import, &context.scope->imports)
		if (import->kind == COG_IMPORT_NAMESPACE &&
			import->namespace == namespace &&
			Cog_TokenPosition_eq(&import->name, &namespace->name))
			return;
	Cog_ImportInfo import = {
		.kind = COG_IMPORT_NAMESPACE,
		.name = namespace->name,
		.namespace = namespace,
	};
	Cog_ScopeInfo_import(context.scope, import);
}
static bool hasImportBinding(Cog_ScopeInfo *scope, Cog_TokenPosition name, Cog_ImportKind kind)
{
	nob_da_foreach(Cog_ImportInfo, import, &scope->imports)
		if (import->kind == kind && Cog_TokenPosition_eq(&import->name, &name))
			return true;
	return false;
}
static void importValueWithTarget(
	Context context,
	Cog_Namespace *namespace,
	Cog_TokenPosition name,
	Cog_TokenPosition qualified
);
static void importValue(Context context, Cog_Namespace *namespace, Cog_TokenPosition name)
{
	importValueWithTarget(context, namespace, name, qualifiedName(namespace, name));
}
static void importValueWithTarget(
	Context context,
	Cog_Namespace *namespace,
	Cog_TokenPosition name,
	Cog_TokenPosition qualified
) {
	if (hasImportBinding(context.scope, name, COG_IMPORT_VALUE))
	{
		Cog_comptimeMessage(COG_MESSAGE_ERRORN, name,
			"Import name %s already exists",
			Cog_TokenPosition_toString(&name));
		return;
	}
	Cog_ImportInfo import = {
		.kind = COG_IMPORT_VALUE,
		.name = name,
		.namespace = namespace,
		.qualified = qualified,
	};
	Cog_ScopeInfo_import(context.scope, import);
}
static void importAlias(Context context, Cog_Namespace *namespace, Cog_TokenPosition name, Cog_Type *type)
{
	if (hasImportBinding(context.scope, name, COG_IMPORT_ALIAS))
	{
		Cog_comptimeMessage(COG_MESSAGE_ERRORN, name,
			"Import name %s already exists",
			Cog_TokenPosition_toString(&name));
		return;
	}
	Cog_ImportInfo import = {
		.kind = COG_IMPORT_ALIAS,
		.name = name,
		.namespace = namespace,
		.type = type,
	};
	Cog_ScopeInfo_import(context.scope, import);
}
static void copyImportInfo(Context context, Cog_ImportInfo import)
{
	if (!hasImportInfo(context.scope, &import))
		Cog_ScopeInfo_import(context.scope, import);
}
static void applyPublicImports(
	Context context,
	Cog_Namespace *namespace,
	bool reexport,
	Cog_NamespaceList *visited
) {
	nob_da_foreach(Cog_Namespace *, seen, visited)
		if (*seen == namespace)
			return;
	da_append(visited, namespace);
	nob_da_foreach(Cog_ImportInfo, import, &namespace->publicImports)
	{
		if (import->kind == COG_IMPORT_NAMESPACE)
		{
			copyImportInfo(context, *import);
			if (reexport && context.namespace != namespace)
				addPublicImport(context.namespace, *import);
			applyPublicImports(context, import->namespace, reexport, visited);
		}
		else if (import->kind == COG_IMPORT_VALUE)
		{
			Cog_ImportInfo visible = {
				.kind = COG_IMPORT_VALUE,
				.name = qualifiedName(namespace, import->name),
				.namespace = import->namespace,
				.qualified = import->qualified,
			};
			copyImportInfo(context, visible);
		}
	}
}
static void importAllPublicItems(
	Context context,
	Cog_Namespace *namespace,
	bool public,
	Cog_NamespaceList *visited
) {
	importNamespace(context, namespace);
	Cog_ImportInfo namespaceImport = {
		.kind = COG_IMPORT_NAMESPACE,
		.name = namespace->name,
		.namespace = namespace,
	};
	if (public)
		addPublicImport(context.namespace, namespaceImport);
	nob_da_foreach(Cog_VarInfo, item, &namespace->items)
	{
		importValue(context, namespace, item->name);
		if (public)
		{
			Cog_ImportInfo import = {
				.kind = COG_IMPORT_VALUE,
				.name = item->name,
				.namespace = namespace,
				.qualified = qualifiedName(namespace, item->name),
			};
			addPublicImport(context.namespace, import);
		}
	}
	nob_da_foreach(Cog_AliasInfo, alias, &namespace->aliases)
	{
		importAlias(context, namespace, *alias->name, alias->type);
		if (public)
			Cog_Namespace_addAlias(context.namespace, *alias);
	}
	nob_da_foreach(Cog_ImportInfo, import, &namespace->publicImports)
	{
		if (import->kind == COG_IMPORT_NAMESPACE)
		{
			copyImportInfo(context, *import);
			if (public)
				addPublicImport(context.namespace, *import);
		}
		else if (import->kind == COG_IMPORT_VALUE)
		{
			importValueWithTarget(context, namespace, import->name, import->qualified);
			if (public)
			{
				Cog_ImportInfo value = {
					.kind = COG_IMPORT_VALUE,
					.name = import->name,
					.namespace = namespace,
					.qualified = import->qualified,
				};
				addPublicImport(context.namespace, value);
			}
		}
	}
	applyPublicImports(context, namespace, public, visited);
}
static void analyzeSelectiveImport(
	Cog_Node *node,
	Context context,
	bool public,
	Cog_NamespaceList *visited
) {
	nob_da_foreach(Cog_ImportTarget, target, &node->import.targets)
	{
		Cog_Namespace *namespace =
			resolveImportPath(context, &target->path, target->path.count);
		if (target->isWildcard)
		{
			if (!namespace)
			{
				Cog_comptimeMessage(COG_MESSAGE_ERRORN,
					target->path.items[target->path.count - 1],
					"Undefined namespace");
				continue;
			}
			importAllPublicItems(context, namespace, public, visited);
			continue;
		}
		if (namespace)
		{
			importNamespace(context, namespace);
			if (public)
			{
				Cog_ImportInfo import = {
					.kind = COG_IMPORT_NAMESPACE,
					.name = namespace->name,
					.namespace = namespace,
				};
				addPublicImport(context.namespace, import);
			}
			applyPublicImports(context, namespace, public, visited);
			continue;
		}
		if (target->isNamespace)
		{
			Cog_comptimeMessage(COG_MESSAGE_ERRORN,
				target->path.items[target->path.count - 1],
				"Undefined namespace");
			continue;
		}
		Cog_Namespace *parent =
			resolveImportPath(context, &target->path, target->path.count - 1);
		if (!parent)
		{
			Cog_comptimeMessage(COG_MESSAGE_ERRORN,
				target->path.items[target->path.count - 1],
				"Undefined namespace");
			continue;
		}
		importNamespace(context, parent);
		if (public)
		{
			Cog_ImportInfo import = {
				.kind = COG_IMPORT_NAMESPACE,
				.name = parent->name,
				.namespace = parent,
			};
			addPublicImport(context.namespace, import);
		}
		Cog_TokenPosition name = target->path.items[target->path.count - 1];
		bool found = false;
		Cog_AliasInfo *alias = Cog_Namespace_searchAliasData(parent, name);
		if (alias)
		{
			importAlias(context, parent, name, alias->type);
			if (public)
				Cog_Namespace_addAlias(context.namespace, *alias);
			found = true;
		}
		Cog_VarInfo *item = Cog_Namespace_searchItemData(parent, name);
		if (item)
		{
			importValue(context, parent, name);
			if (public)
			{
				Cog_ImportInfo import = {
					.kind = COG_IMPORT_VALUE,
					.name = name,
					.namespace = parent,
					.qualified = qualifiedName(parent, name),
				};
				addPublicImport(context.namespace, import);
			}
			found = true;
		}
		Cog_ImportInfo *publicValue = findPublicValue(parent, name);
		if (publicValue)
		{
			importValueWithTarget(context, parent, name, publicValue->qualified);
			if (public)
			{
				Cog_ImportInfo import = {
					.kind = COG_IMPORT_VALUE,
					.name = name,
					.namespace = parent,
					.qualified = publicValue->qualified,
				};
				addPublicImport(context.namespace, import);
			}
			found = true;
		}
		if (!found)
			Cog_comptimeMessage(COG_MESSAGE_ERRORN, name,
				"Undefined public item");
		applyPublicImports(context, parent, public, visited);
	}
}
static void analyzeImport(Cog_Node *node, Context context, bool public)
{
	Cog_NamespaceList visited = {0};
	if (node->import.selective)
	{
		analyzeSelectiveImport(node, context, public, &visited);
		node->retType = &COG_TYPE_VOID_OBJ;
		if (visited.items)
			free(visited.items);
		return;
	}
	Cog_Namespace *foundNamespace;
	if (!(foundNamespace = isValidNamespace(node->import.value, context.scope, context.namespace, true, true)))
	{
		if (visited.items)
			free(visited.items);
		return;
	}
	if (node->import.hasAlias)
	{
		nob_da_foreach(Cog_ImportInfo, import, &context.scope->imports)
			if (import->kind == COG_IMPORT_NAMESPACE &&
				Cog_TokenPosition_eq(&import->name, &node->import.alias))
			{
				Cog_comptimeMessage(COG_MESSAGE_ERRORN, node->import.alias,
					"Namespace alias %s already exists",
					Cog_TokenPosition_toString(&node->import.alias));
				if (visited.items)
					free(visited.items);
				return;
			}
	}
	Cog_ImportInfo import = {
		.kind = COG_IMPORT_NAMESPACE,
		.name = node->import.hasAlias ? node->import.alias : foundNamespace->name,
		.namespace = foundNamespace,
		.isAlias = node->import.hasAlias,
	};
	Cog_ScopeInfo_import(context.scope, import);
	if (public)
		addPublicImport(context.namespace, import);
	applyPublicImports(context, foundNamespace, public, &visited);
	if (visited.items)
		free(visited.items);
	node->retType = &COG_TYPE_VOID_OBJ;
}
static void analyzeImpl(Cog_Node *node, Context context)
{
	node->retType = &COG_TYPE_VOID_OBJ;
	switch (node->type)
	{
	case COG_NODE_NUMBER_LIT: analyzeNumberLit(node, context); break;
	case COG_NODE_UNUMBER_LIT: analyzeUNumberLit(node, context); break;
	case COG_NODE_UNIVERSAL_NUMBER_LIT: analyzeUniversalNumberLit(node, context); break;
	case COG_NODE_FNUMBER_LIT: analyzeFNumberLit(node, context); break;
	case COG_NODE_SYMBOL: analyzeSymbol(node, context); break;
	case COG_NODE_BLOCK: analyzeBlock(node, context); break;
	case COG_NODE_INFIX: analyzeInfix(node, context); break;
	case COG_NODE_EXIT: analyzeExit(node, context); break;
	case COG_NODE_CAST: analyzeCast(node, context); break;
	case COG_NODE_NEGATION: analyzeNegation(node, context); break;
	case COG_NODE_VAR_DECL: analyzeVarDecl(node, context, false); break;
	case COG_NODE_SCOPE: COG_PANIC("Node of type SCOPE should not be present in not analyzed ast");
	case COG_NODE_FALSE_:
	case COG_NODE_TRUE_: analyzeBool(node, context); break;
	case COG_NODE_YIELD: analyzeYield(node, context); break;
	case COG_NODE_RETURN: analyzeReturn(node, context); break;
	case COG_NODE_IF: analyzeIf(node, context); break;
	case COG_NODE_NOT: analyzeNot(node, context); break;
	case COG_NODE_WHILE: analyzeWhile(node, context); break;
	case COG_NODE_BREAK: analyzeBreak(node, context); break;
	case COG_NODE_NEW: analyzeNew(node, context); break;
	case COG_NODE_SUBSCRIPT: analyzeSubscript(node, context); break;
	case COG_NODE_SIZEOF: analyzeSizeof(node, context); break;
	case COG_NODE_NULL: analyzeNull(node, context); break;
	case COG_NODE_UNWRAP: analyzeUnwrap(node, context); break;
	case COG_NODE_CHECK: analyzeCheck(node, context); break;
	case COG_NODE_TUPLE: analyzeTuple(node, context); break;
	case COG_NODE_PARAMETER: analyzeParameter(node, context); break;
	case COG_NODE_CALL: analyzeCall(node, context); break;
	case COG_NODE_ALIAS: analyzeAlias(node, context, false); break;
	case COG_NODE_CHAR: analyzeChar(node, context); break;
	case COG_NODE_STRING: analyzeString(node, context); break;
	case COG_NODE_REALLOC: analyzeRealloc(node, context); break;
	case COG_NODE_TOSTRING: analyzeToString(node, context); break;
	case COG_NODE_PUBLIC: Cog_comptimeMessage(COG_MESSAGE_ERROR, node->pos, "Illegal node"); break;
	case COG_NODE_NAMESPACE: analyzeNamespace(node, context); break;
	case COG_NODE_IMPORT: analyzeImport(node, context, false); break;
	}
}
static void analyze(Cog_Node **node, Context context)
{
	if ((*node)->type == COG_NODE_BLOCK)
		*node = analyzeScope(*node, context);
	else if ((*node)->type == COG_NODE_PUBLIC)
		*node = analyzePublic(*node, context);
	else if ((*node)->type == COG_NODE_INFIX && (*node)->infix.type == COG_INFIX_NAMESPACE)
		analyzeNamespaceAccess(node, context);
	else
		analyzeImpl(*node, context);
}
void Cog_analyze(Cog_Node **node, Cog_Globals *globals)
{
	Cog_BlockContext blockContext = {0};
	Cog_ScopeInfo scope = {
		.isGlobals = true,
	};
	da_foreach(Cog_GlobalValue, value, globals)
		Cog_ScopeInfo_declare(
			&scope, (Cog_VarInfo){
				.name = Cog_TokenPosition_fromString(value->name),
				.type = value->type,
				.mutable = value->isMutable,
			}, false
		);
	Context context = {
		.scope = &scope,
		.blockContext = &blockContext,
		.namespace = Cog_Namespace_make(Cog_TokenPosition_fromString("root"), NULL),
	};
	*node = analyzeScope(*node, context);
	Cog_Node_preOrderTraversal(*node, finalizeUniversalNode, NULL);
#ifdef COG_DEBUG
	printf("//// NAMESPACE TREE ////\n");
	Cog_Namespace_print(context.namespace);
#endif
	Cog_Namespace_free(context.namespace);
	free(scope.vars.items);
}
