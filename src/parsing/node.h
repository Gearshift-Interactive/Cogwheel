#pragma once

#include "analysis/type.h"
#include "lexing/token.h"

#define COG_INFIX_TYPE \
	COG_X(ASSIGN, =) \
	COG_X(ADD, +) \
	COG_X(SUB, -) \
	COG_X(DIV, /) \
	COG_X(MUL, *) \
	COG_X(POW, ^) \
	COG_X(AND, and) \
	COG_X(OR, or) \
	COG_X(EQ, ==) \
	COG_X(GT, >) \
	COG_X(LT, <) \
	COG_X(EGT, >=) \
	COG_X(ELT, <=) \
	COG_X(NEQ, !=) \
	COG_X(FUNC, ->) \
	COG_X(NAMESPACE, ::) \

typedef enum {
#define COG_X(name, op) COG_INFIX_##name,
	COG_INFIX_TYPE
#undef COG_X
} Cog_InfixType;

#define COG_NODE_TYPE  \
	COG_X(NUMBER_LIT) \
	COG_X(UNUMBER_LIT) \
	COG_X(UNIVERSAL_NUMBER_LIT) \
	COG_X(FNUMBER_LIT) \
	COG_X(SYMBOL) \
	COG_X(BLOCK) \
	COG_X(INFIX) \
	COG_X(NEGATION) \
	COG_X(EXIT) \
	COG_X(RETURN) \
	COG_X(CAST) \
	COG_X(VAR_DECL) \
	COG_X(SCOPE) \
	COG_X(TRUE_) \
	COG_X(FALSE_) \
	COG_X(YIELD) \
	COG_X(IF) \
	COG_X(NOT) \
	COG_X(WHILE) \
	COG_X(BREAK) \
	COG_X(NEW) \
	COG_X(SUBSCRIPT) \
	COG_X(SIZEOF) \
	COG_X(NULL) \
	COG_X(UNWRAP) \
	COG_X(CHECK) \
	COG_X(TUPLE) \
	COG_X(PARAMETER) \
	COG_X(CALL) \
	COG_X(ALIAS) \
	COG_X(CHAR) \
	COG_X(STRING) \
	COG_X(REALLOC) \
	COG_X(TOSTRING) \
	COG_X(PUBLIC) \
	COG_X(IMPORT) \
	COG_X(NAMESPACE) \

typedef enum {
#define COG_X(NAME) COG_NODE_##NAME,
	COG_NODE_TYPE
#undef COG_X
} Cog_NodeType;

typedef struct {
	Cog_TokenPosition *items;
	size_t count, capacity;
} Cog_ImportPath;

typedef struct {
	Cog_ImportPath path;
	bool isNamespace;
	bool isWildcard;
} Cog_ImportTarget;

typedef struct {
	Cog_ImportTarget *items;
	size_t count, capacity;
} Cog_ImportTargetList;

typedef struct Cog_Node {
	Cog_NodeType type;
	union {
		struct {
			Cog_Token token;
			size_t scopeIndex;
			size_t scopeDepth;
			bool isMutable;
		} symbol;
		struct { int64_t value; } numLit;
		struct { uint64_t value; } unumLit;
		struct { uint64_t value; } universalLit;
		struct { double value; } floatLit;
		struct {
			struct Cog_Node **items;
			size_t count, capacity;
			Cog_TokenPosition posEnd;
			enum {
				COG_BLOCK_REGULAR = 0,
				COG_BLOCK_FILE_ROOT,
			} type;
		} block;
		struct {
			struct Cog_Node *left, *right;
			Cog_InfixType type;
			Cog_Type *funcRetType;  // only for function declaration
			bool funcBlock;
		} infix;
		struct {
			struct Cog_Node *assign;
			bool mut;
		} let;
		struct {
			struct Cog_Node *value;
		} exit, negation, yield, not, loopBreak, sizeOf, unwrap, check,
		toString, public;
		struct {
			struct Cog_Node *value;
		} returnStmt;
		struct {
			struct Cog_Node *value;
			Cog_TokenPosition alias;
			bool hasAlias;
			Cog_ImportTargetList targets;
			bool selective;
		} import;
		struct {
			struct Cog_Node *value;
			Cog_Type *target;
		} cast;
		struct {
			struct Cog_Node *value;
			Cog_Type *type;
			Cog_Token name;
			size_t scopeIndex, scopeDepth;
			bool isMutable;
		} var_decl;
		struct {
			struct Cog_Node *child;
			size_t size;
		} scope;
		struct {
			struct Cog_Node *cond, *truthy, *falsy;
		} ifelse;
		struct {
			struct Cog_Node *cond, *body, *elseBlock;
		} whileLoop;
		struct {
			enum { COG_NEW_ARRAY_PLACEHOLDER, COG_NEW_ARRAY, COG_NEW_EMPTY_ARRAY } kind;
			Cog_Type *type;
			union {
				struct {
					struct Cog_Node **items;
					size_t count, capacity;
				} arrayItems;
				struct {
					struct Cog_Node *itemCount, *placeholderValue;
				} arrayPlaceholder;
			};
		} new;
		struct {
			struct Cog_Node *value, *index;
		} subscript;
		struct {
			struct Cog_Node **items;
			size_t count, capacity;
		} tuple;
		struct {
			Cog_Type *type;
			Cog_Token name;
			bool isMutable;
			bool isVarArg;
		} funcParam;
		struct {
			struct Cog_Node *function, *args;
		} call;
		struct {
			Cog_Token name;
			Cog_Type *type;
		} alias;
		struct { uint32_t value; } charLit;
		struct {
			uint32_t *items;
			size_t count, capacity;
		} stringLit;
		struct {
			struct Cog_Node *array, *newSize, *fillValue;
		} realloc;
		struct {
			struct Cog_Node *value;
			Cog_TokenPosition name;
		} namespace;
	};
	Cog_Type *retType;
	bool unreachable;
	bool hasReturn;
	Cog_TokenPosition pos;
} Cog_Node;

typedef struct {
	enum {
		COG_NODE_VISIT_CONTINUE = 0,
		COG_NODE_VISIT_SKIP,  // Skips the traversal of child nodes
				 // for pre-order traversal only
		COG_NODE_VISIT_STOP,  // Completely stops the entire traversal
	} status;
	void *userdata;  // This updated userdata will be passed to child nodes
			 // for pre-order traversal only
	void *result;  // this value will be returned from traversal function
} Cog_Node_VisitResult;

typedef Cog_Node_VisitResult (*Cog_Node_VisitCallback)(Cog_Node *, void *userdata);

const char *Cog_InfixType_toString(const Cog_InfixType *);
Cog_Node *Cog_Node_make(Cog_TokenPosition);
Cog_Node *Cog_Node_makeRaw(void);
void Cog_Node_printImpl(const Cog_Node *node, const size_t indent);
void Cog_Node_print(const Cog_Node *);
// 1. Visit the current node (call callback)
// 2. Recursively traverse current node's subtrees
void *Cog_Node_preOrderTraversal(Cog_Node *, Cog_Node_VisitCallback, void *userdata);
// 1. Recursively traverse current node's subtrees
// 2. Visit the current node (call callback)
void *Cog_Node_postOrderTraversal(Cog_Node *, Cog_Node_VisitCallback, void *userdata);
void Cog_Node_free(const Cog_Node *);
