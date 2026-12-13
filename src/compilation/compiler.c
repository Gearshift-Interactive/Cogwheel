#include "compiler.h"
#include "error.h"
#include "chunk_builder.h"

typedef enum {
	CONT_NULL = 0,
	CONT_BLOCK,
	CONT_LOOP,
	CONT_FUNCTION,
} ContextType;

typedef struct Context {
	ContextType type;
	union {
		struct {
			union { size_t *items, *yields, *breaks; };
			size_t count, capacity,
				length;
		} block;
		struct {
			struct { size_t *items, count, capacity; } breaks;
			size_t length;
		} loop;
		struct {
			size_t *items;
			size_t count, capacity;
		} function;
	};
	struct Context *parent;
} Context;

static Context *Context_findParent(Context *this, ContextType type)
{
	for (Context *current = this; current; current = current->parent)
		if (current->type == type)
			return current;
	return NULL;
}
static size_t Context_findParentDepth(Context *this, ContextType type)
{
	size_t result = 0;
	for (Context *current = this; current; current = current->parent)
		if (current->type == type)
			return result;
		else
			result++;
	COG_PANIC("Couln't find scope parent");
}
static size_t Context_countBlockScopes(Context *this, ContextType type)
{
	size_t result = 0;
	for (Context *current = this; current; current = current->parent)
	{
		if (current->type == type)
			return result;
		if (current->type == CONT_BLOCK)
			result++;
	}
	COG_PANIC("Couln't find function context");
}

#define PUSH_OP(OP) do { \
	da_append(&this->instr, (uint8_t)OP); \
	resultSize++; \
} while(0)
#define PUSH_DATA(T, VALUE) do { \
	uint8_t buffer[sizeof(T)] = {0}; \
	*(T*)buffer = (VALUE); \
	for (size_t i = 0; i < ARRAY_LEN(buffer); i++) \
		da_append(&this->instr, buffer[i]); \
	resultSize += sizeof(T); \
} while(0)
#define ACQUIRE_DATA(T) do { \
	Chunk_acquireData(this, sizeof(T)); \
	resultSize += sizeof(T); \
} while(0);
#define CHUNK_PTR(I) Chunk_idxToPtr(this, I)

static void *Chunk_idxToPtr(Cog_ChunkBuilder *this, size_t index)
{
	return this->instr.items + index;
}
__attribute__((unused)) static void *Chunk_acquireData(Cog_ChunkBuilder *this, size_t size)
{
	void *result = this->instr.items + this->instr.count;
	for (size_t i = 0; i < size; i++) \
		da_append(&this->instr, 0); \
	return result;
}

static Cog_ChunkBuilder compileImpl(const Cog_Node *tree, bool shouldFree);
static Cog_ChunkBuilder compileFunctionBody(const Cog_Node *tree);
static size_t compileNode(Cog_ChunkBuilder *this, const Cog_Node *node, Context *context);

static size_t compileCast(Cog_ChunkBuilder *this, const Cog_Node *node, __attribute__((unused)) Context *context)
{
	size_t resultSize = 0;
	Cog_Opcode op = 0;
	switch (node->cast.target->kind)
	{
	case COG_TYPE_INT:
		switch (node->cast.value->retType->kind)
		{
		case COG_TYPE_UINT:
			op = COG_OP_CAST_UTOI;
			break;
		case COG_TYPE_FLOAT:
			op = COG_OP_CAST_FTOI;
			break;
		default: {}
		}
		break;
	case COG_TYPE_UINT:
		switch (node->cast.value->retType->kind)
		{
		case COG_TYPE_INT:
			op = COG_OP_CAST_ITOU;
			break;
		case COG_TYPE_FLOAT:
			op = COG_OP_CAST_FTOU;
			break;
		default: {}
		}
		break;
	case COG_TYPE_FLOAT:
		switch (node->cast.value->retType->kind)
		{
		case COG_TYPE_INT:
			op = COG_OP_CAST_ITOF;
			break;
		case COG_TYPE_UINT:
			op = COG_OP_CAST_UTOF;
			break;
		default: {}
		}
		break;
	// case ATOM_STRING:
	// 	break;
	// case ATOM_BOOL:
	// 	break;
	default:
		Cog_comptimeMessage(COG_MESSAGE_ERROR, node->pos, "Invalid cast target");
		break;
	}
	if (op)
		da_append(&this->instr, op);
	return resultSize;
}

static size_t compileAssignment(Cog_ChunkBuilder *this, const Cog_Node *node, Context *context)
{
	fflush(stdout);
	size_t resultSize = 0;
	switch (node->infix.left->type) {
	case COG_NODE_SYMBOL:
		compileNode(this, node->infix.right, context);
		PUSH_OP(COG_OP_SCOPE_WRITE);
		PUSH_DATA(size_t, node->infix.left->symbol.scopeDepth);
		PUSH_DATA(size_t, node->infix.left->symbol.scopeIndex);
		break;
	case COG_NODE_SUBSCRIPT:
		compileNode(this, node->infix.left->subscript.value, context);
		compileNode(this, node->infix.left->subscript.index, context);
		compileNode(this, node->infix.right, context);
		PUSH_OP(COG_OP_GC_ASSIGN_FROMSTACK);
		break;
	default:
		COG_PANIC("Can't compile unassignable lvalue");
	}
	return resultSize;
}
static size_t compileInfix(Cog_ChunkBuilder *this, const Cog_Node *node, Context *context)
{
	size_t resultSize = 0;
	if (node->infix.type == COG_INFIX_AND)
	{
		compileNode(this, node->infix.left, context);
		PUSH_OP(COG_OP_JUMPF_IFN_R);
		size_t addr = this->instr.count;
		PUSH_DATA(size_t, 0);
		PUSH_OP(COG_OP_POP);
		compileNode(this, node->infix.right, context);
		*(size_t*)CHUNK_PTR(addr) = this->instr.count - addr;
		return resultSize;
	}
	if (node->infix.type == COG_INFIX_OR)
	{
		compileNode(this, node->infix.left, context);
		PUSH_OP(COG_OP_JUMPF_IF_R);
		size_t addr = this->instr.count;
		PUSH_DATA(size_t, 0);
		PUSH_OP(COG_OP_POP);
		compileNode(this, node->infix.right, context);
		*(size_t*)CHUNK_PTR(addr) = this->instr.count - addr;
		// PUSH_OP(COG_OP_CLOAD_TRUE);
		return resultSize;
	}
	if (node->infix.type != COG_INFIX_ASSIGN && node->infix.type != COG_INFIX_FUNC)
	{
		compileNode(this, node->infix.left, context);
		compileNode(this, node->infix.right, context);
	}
	switch (node->infix.type)
	{
	case COG_INFIX_FUNC: {
		Cog_ChunkBuilder funcChunk = compileFunctionBody(node->infix.right->scope.child);
		da_append(&this->functions, Cog_ChunkBuilder_finalize(funcChunk));
		PUSH_OP(COG_OP_CLOAD_FUNC);
		PUSH_DATA(size_t, this->functions.count - 1);
	} break;
	case COG_INFIX_ASSIGN:
		compileAssignment(this, node, context);
		break;
	case COG_INFIX_ADD:
		switch (node->retType->kind)
		{
		case COG_TYPE_INT:
			PUSH_OP(COG_OP_ADD_INT);
			break;
		case COG_TYPE_UINT:
			PUSH_OP(COG_OP_ADD_UINT);
			break;
		case COG_TYPE_FLOAT:
			PUSH_OP(COG_OP_ADD_FLOAT);
			break;
		case COG_TYPE_ARRAY:
			PUSH_OP(COG_OP_GC_CONCAT);
			break;
		default:
			COG_PANIC("Unsupported type for infix: %s", Cog_Type_toString(node->retType));
			break;
		}
		break;
	case COG_INFIX_SUB:
		switch (node->retType->kind)
		{
		case COG_TYPE_INT:
			PUSH_OP(COG_OP_SUB_INT);
			break;
		case COG_TYPE_UINT:
			PUSH_OP(COG_OP_SUB_UINT);
			break;
		case COG_TYPE_FLOAT:
			PUSH_OP(COG_OP_SUB_FLOAT);
			break;
		default:
			COG_PANIC("Unsupported type for infix: %s", Cog_Type_toString(node->retType));
			break;
		}
		break;
	case COG_INFIX_MUL:
		if (
			node->infix.left->retType->kind == COG_TYPE_ARRAY &&
			node->infix.right->retType->kind == COG_TYPE_UINT
		) {
			PUSH_OP(COG_OP_GC_REPEAT);
			break;
		}
		switch (node->retType->kind)
		{
		case COG_TYPE_INT:
			PUSH_OP(COG_OP_MUL_INT);
			break;
		case COG_TYPE_UINT:
			PUSH_OP(COG_OP_MUL_UINT);
			break;
		case COG_TYPE_FLOAT:
			PUSH_OP(COG_OP_MUL_FLOAT);
			break;
		default:
			COG_PANIC("Unsupported type for infix: %s", Cog_Type_toString(node->retType));
			break;
		}
		break;
	case COG_INFIX_DIV:
		switch (node->retType->kind)
		{
		case COG_TYPE_INT:
			PUSH_OP(COG_OP_DIV_INT);
			break;
		case COG_TYPE_UINT:
			PUSH_OP(COG_OP_DIV_UINT);
			break;
		case COG_TYPE_FLOAT:
			PUSH_OP(COG_OP_DIV_FLOAT);
			break;
		default:
			COG_PANIC("Unsupported type for infix: %s", Cog_Type_toString(node->retType));
			break;
		}
		break;
	case COG_INFIX_POW:
		switch (node->retType->kind)
		{
		case COG_TYPE_INT:
			PUSH_OP(COG_OP_POW_INT);
			break;
		case COG_TYPE_UINT:
			PUSH_OP(COG_OP_POW_UINT);
			break;
		case COG_TYPE_FLOAT:
			PUSH_OP(COG_OP_POW_FLOAT);
			break;
		default:
			COG_PANIC("Unsupported type for infix: %s", Cog_Type_toString(node->retType));
			break;
		}
		break;
	case COG_INFIX_OR:
		PUSH_OP(COG_OP_OR);
		break;
	case COG_INFIX_AND:
		PUSH_OP(COG_OP_AND);
		break;
	case COG_INFIX_EQ:
		switch (node->infix.left->retType->kind)
		{
		case COG_TYPE_CHAR:
			PUSH_OP(COG_OP_EQ_CHAR);
			break;
		case COG_TYPE_INT:
			PUSH_OP(COG_OP_EQ_INT);
			break;
		case COG_TYPE_UINT:
			PUSH_OP(COG_OP_EQ_UINT);
			break;
		case COG_TYPE_FLOAT:
			PUSH_OP(COG_OP_EQ_FLOAT);
			break;
		default:
			COG_PANIC("Unsupported type for infix: %s", Cog_Type_toString(node->retType));
			break;
		}
		break;
	case COG_INFIX_NEQ:
		switch (node->infix.left->retType->kind)
		{
		case COG_TYPE_CHAR:
			PUSH_OP(COG_OP_NEQ_CHAR);
			break;
		case COG_TYPE_INT:
			PUSH_OP(COG_OP_NEQ_INT);
			break;
		case COG_TYPE_UINT:
			PUSH_OP(COG_OP_NEQ_UINT);
			break;
		case COG_TYPE_FLOAT:
			PUSH_OP(COG_OP_NEQ_FLOAT);
			break;
		default:
			COG_PANIC("Unsupported type for infix: %s", Cog_Type_toString(node->retType));
			break;
		}
		break;
	case COG_INFIX_LT:
		switch (node->infix.left->retType->kind)
		{
		case COG_TYPE_INT:
			PUSH_OP(COG_OP_LT_INT);
			break;
		case COG_TYPE_UINT:
			PUSH_OP(COG_OP_LT_UINT);
			break;
		case COG_TYPE_FLOAT:
			PUSH_OP(COG_OP_LT_FLOAT);
			break;
		default:
			COG_PANIC("Unsupported type for infix: %s", Cog_Type_toString(node->retType));
			break;
		}
		break;
	case COG_INFIX_GT:
		switch (node->infix.left->retType->kind)
		{
		case COG_TYPE_INT:
			PUSH_OP(COG_OP_GT_INT);
			break;
		case COG_TYPE_UINT:
			PUSH_OP(COG_OP_GT_UINT);
			break;
		case COG_TYPE_FLOAT:
			PUSH_OP(COG_OP_GT_FLOAT);
			break;
		default:
			COG_PANIC("Unsupported type for infix: %s", Cog_Type_toString(node->retType));
			break;
		}
		break;
	case COG_INFIX_ELT:
		switch (node->infix.left->retType->kind)
		{
		case COG_TYPE_INT:
			PUSH_OP(COG_OP_ELT_INT);
			break;
		case COG_TYPE_UINT:
			PUSH_OP(COG_OP_ELT_UINT);
			break;
		case COG_TYPE_FLOAT:
			PUSH_OP(COG_OP_ELT_FLOAT);
			break;
		default:
			COG_PANIC("Unsupported type for infix: %s", Cog_Type_toString(node->retType));
			break;
		}
		break;
	case COG_INFIX_EGT:
		switch (node->infix.left->retType->kind)
		{
		case COG_TYPE_INT:
			PUSH_OP(COG_OP_EGT_INT);
			break;
		case COG_TYPE_UINT:
			PUSH_OP(COG_OP_EGT_UINT);
			break;
		case COG_TYPE_FLOAT:
			PUSH_OP(COG_OP_EGT_FLOAT);
			break;
		default:
			COG_PANIC("Unsupported type for infix: %s", Cog_Type_toString(node->retType));
			break;
		}
		break;
	case COG_INFIX_NAMESPACE:
		COG_PANIC("Unimplemented");
		break;
	}
	return resultSize;
}
static size_t compileNode(Cog_ChunkBuilder *this, const Cog_Node *node, Context *context)
{
	if (node->unreachable)
		return 0;
	size_t resultSize = 0;
	size_t pos1, pos2, depth;
	Context childContext = {0};
	Context *workingContext;
	switch (node->type)
	{
	case COG_NODE_NUMBER_LIT:
		da_append(&this->intConsts, node->numLit.value);
		PUSH_OP(COG_OP_CLOAD_INT);
		PUSH_DATA(size_t, this->intConsts.count - 1);
		break;
	case COG_NODE_UNUMBER_LIT:
		da_append(&this->uintConsts, node->unumLit.value);
		PUSH_OP(COG_OP_CLOAD_UINT);
		PUSH_DATA(size_t, this->uintConsts.count - 1);
		break;
	case COG_NODE_UNIVERSAL_NUMBER_LIT:
		COG_PANIC("Unresolved universal integer literal");
		break;
	case COG_NODE_FNUMBER_LIT:
		da_append(&this->floatConsts, node->floatLit.value);
		PUSH_OP(COG_OP_CLOAD_FLOAT);
		PUSH_DATA(size_t, this->floatConsts.count - 1);
		break;
	case COG_NODE_SYMBOL:
		PUSH_OP(COG_OP_SCOPE_READ);
		PUSH_DATA(size_t, node->symbol.scopeDepth);
		PUSH_DATA(size_t, node->symbol.scopeIndex);
		break;
	case COG_NODE_BLOCK:
		childContext = (Context) {
			.type = CONT_BLOCK,
			.parent = context,
		};
		da_foreach(struct Cog_Node*, child, &node->block)
		{
			childContext.block.length += compileNode(this, *child, &childContext);
			if ((*child)->retType != &COG_TYPE_VOID_OBJ && (*child)->type != COG_NODE_YIELD)
			{
				PUSH_OP(COG_OP_POP);
				childContext.block.length++;
			}
		}
		da_foreach(size_t, yield, &childContext.block)
			*(size_t*)CHUNK_PTR(*yield) = this->instr.count - *yield;
		if(childContext.block.items)
			free(childContext.block.items);
		break;
	case COG_NODE_INFIX:
		compileInfix(this, node, context);
		break;
	case COG_NODE_EXIT:
		compileNode(this, node->exit.value, context);
		PUSH_OP(COG_OP_EXIT);
		break;
	case COG_NODE_CAST:
		compileNode(this, node->cast.value, context);
		compileCast(this, node, context);
		break;
	case COG_NODE_NEGATION:
		compileNode(this, node->negation.value, context);
		switch (node->retType->kind)
		{
		case (COG_TYPE_INT):
			PUSH_OP(COG_OP_NEG_INT);
			break;
		case (COG_TYPE_FLOAT):
			PUSH_OP(COG_OP_NEG_FLOAT);
			break;
		default:
			COG_PANIC("Unsupported type for negation: %s", Cog_Type_toString(node->retType));
			break;
		}
		break;
	case COG_NODE_SCOPE:
		PUSH_OP(COG_OP_SCOPE_ENTER);
		PUSH_DATA(size_t, node->scope.size);
		compileNode(this, node->scope.child, context);
		PUSH_OP(COG_OP_SCOPE_EXIT);
		break;
	case COG_NODE_VAR_DECL:
		compileNode(this, node->var_decl.value, context);
		PUSH_OP(COG_OP_SCOPE_WRITE);
		PUSH_DATA(size_t, node->var_decl.scopeDepth);
		PUSH_DATA(size_t, node->var_decl.scopeIndex);
		break;
	case COG_NODE_TRUE_:
		PUSH_OP(COG_OP_CLOAD_TRUE);
		break;
	case COG_NODE_FALSE_:
		PUSH_OP(COG_OP_CLOAD_FALSE);
		break;
	case COG_NODE_RETURN:
		workingContext = Context_findParent(context, CONT_FUNCTION);
		if (!workingContext)
			COG_PANIC("Return outside function");
		if (node->returnStmt.value)
			compileNode(this, node->returnStmt.value, context);
		depth = Context_countBlockScopes(context, CONT_FUNCTION);
		for (size_t i = 0; i < depth; i++)
			PUSH_OP(COG_OP_SCOPE_EXIT);
		PUSH_OP(COG_OP_JUMPF);
		da_append(&workingContext->function, this->instr.count);
		PUSH_DATA(size_t, 0);
		break;
	case COG_NODE_YIELD:
		workingContext = Context_findParent(context, CONT_BLOCK);
		compileNode(this, node->yield.value, context);
		PUSH_OP(COG_OP_JUMPF);
		da_append(&workingContext->block, this->instr.count);
		PUSH_DATA(size_t, 0);
		break;
	case COG_NODE_IF:
		compileNode(this, node->ifelse.cond, context);
		PUSH_OP(COG_OP_JUMPF_IFN);
		pos1 = this->instr.count;
		PUSH_DATA(size_t, 0);
		compileNode(this, node->ifelse.truthy, context);
		if (node->ifelse.falsy)
		{
			PUSH_OP(COG_OP_JUMPF);
			pos2 = this->instr.count;
			PUSH_DATA(size_t, 0);
		}
		*(size_t*)CHUNK_PTR(pos1) = this->instr.count - pos1;
		if (node->ifelse.falsy)
		{
			compileNode(this, node->ifelse.falsy, context);
			*(size_t*)CHUNK_PTR(pos2) = this->instr.count - pos2;
		}
		break;
	case COG_NODE_NOT:
		compileNode(this, node->not.value, context);
		PUSH_OP(COG_OP_NOT);
		break;
	case COG_NODE_WHILE:
		childContext = (Context){
			.type = CONT_LOOP,
			.parent = context,
		};
		pos2 = this->instr.count;
		compileNode(this, node->whileLoop.cond, context);
		PUSH_OP(COG_OP_JUMPF_IFN);
		pos1 = this->instr.count;
		PUSH_DATA(size_t, 0);
		childContext.loop.length += compileNode(this, node->whileLoop.body, &childContext);
		if (node->whileLoop.body->retType != &COG_TYPE_VOID_OBJ)
		{
			PUSH_OP(COG_OP_POP);
			childContext.loop.length++;
		}
		PUSH_OP(COG_OP_JUMPB);
		PUSH_DATA(size_t, this->instr.count - pos2);
		// back to condition
		*(size_t*)CHUNK_PTR(pos1) = this->instr.count - pos1;
		if (node->whileLoop.elseBlock)
		{
			compileNode(this, node->whileLoop.elseBlock, context);
			// if (node->whileLoop.elseBlock->retType != &COG_TYPE_VOID_OBJ)
			// 	PUSH_OP(COG_OP_JUMPB);
		}
		da_foreach(size_t, break_, &childContext.loop.breaks)
			// breaks
			*(size_t*)CHUNK_PTR(*break_) = this->instr.count - *break_;
		if(childContext.loop.breaks.items)
			free(childContext.loop.breaks.items);
		break;
	case COG_NODE_BREAK:
		workingContext = Context_findParent(context, CONT_LOOP);
		if (node->loopBreak.value)
			compileNode(this, node->loopBreak.value, context);
		depth = Context_findParentDepth(context, CONT_LOOP);
		for (size_t i = 0; i < depth; i++)
			PUSH_OP(COG_OP_SCOPE_EXIT);
		PUSH_OP(COG_OP_JUMPF);
		da_append(&workingContext->loop.breaks, this->instr.count);
		PUSH_DATA(size_t, 0);
		break;
	case COG_NODE_NEW:
		// TODO
		if (node->retType->kind != COG_TYPE_ARRAY)
			COG_PANIC("Compiling non-array \"new\"");
		// switch (node->new.kind)
		// {
		// case NEW_OBJ: {
		// 	compileNode(this, node->new.builderArgs.items[0], context);
		// 	for(size_t i = 0; i < node->new.type->array.size; i++)
		// 	{
		// 		PUSH_OP(COG_OP_GC_ASSIGNCOPY);
		// 		PUSH_DATA(size_t, i);
		// 	}
		// 	PUSH_OP(COG_OP_POP);
		// } break;
		// case COG_NEW_ARRAY: {
		// 	size_t i = 0;
		// 	da_foreach(Cog_Node*, item, &node->new.arrayItems)
		// 	{
		// 		compileNode(this, *item, context);
		// 		PUSH_OP(COG_OP_GC_ASSIGN);
		// 		PUSH_DATA(size_t, i);
		// 		i++;
		// 	}
		// } break;
		// }
		switch (node->new.kind)
		{
		case COG_NEW_EMPTY_ARRAY: {
			PUSH_OP(COG_OP_GC_ALLOC);
			PUSH_DATA(size_t, 0);
		} break;
		case COG_NEW_ARRAY: {
			PUSH_OP(COG_OP_GC_ALLOC);
			PUSH_DATA(size_t, node->retType->array.size);
			size_t i = 0;
			da_foreach(Cog_Node*, item, &node->new.arrayItems)
			{
				compileNode(this, *item, context);
				PUSH_OP(COG_OP_GC_ASSIGN);
				PUSH_DATA(size_t, i);
				i++;
			}
		} break;
		case COG_NEW_ARRAY_PLACEHOLDER: {
			compileNode(this, node->new.arrayPlaceholder.itemCount, context);
			PUSH_OP(COG_OP_GC_ALLOC_FROMSTACK);
			compileNode(this, node->new.arrayPlaceholder.placeholderValue, context);
			PUSH_OP(COG_OP_GC_FILL);
		} break;
		}
		break;
	case COG_NODE_SUBSCRIPT:
		compileNode(this, node->subscript.value, context);
		compileNode(this, node->subscript.index, context);
		PUSH_OP(COG_OP_GC_ACCESS_FROMSTACK);
		break;
	case COG_NODE_SIZEOF:
		compileNode(this, node->sizeOf.value, context);
		PUSH_OP(COG_OP_GC_SIZEOF);
		break;
	case COG_NODE_NULL:
		PUSH_OP(COG_OP_CLOAD_NULL);
		break;
	case COG_NODE_UNWRAP:
		compileNode(this, node->unwrap.value, context);
		PUSH_OP(COG_OP_OPT_UNWRAP);
		break;
	case COG_NODE_CHECK:
		compileNode(this, node->check.value, context);
		PUSH_OP(COG_OP_OPT_CHECK);
		break;
	case COG_NODE_CALL:
		if (node->call.function->retType->function.isNative)
		{
			for (size_t i = 0; i < node->call.args->tuple.count; i++)
				compileNode(this, node->call.args->tuple.items[i], context);
			compileNode(this, node->call.function, context);
			PUSH_OP(COG_OP_CALLN);
			PUSH_DATA(size_t, node->call.args->tuple.count);
			break;
		}
		for (size_t i = 0; i < node->call.args->tuple.count; i++)
		{
			if (i == node->call.function->retType->function.args.count)
			{
				PUSH_OP(COG_OP_GC_ALLOC);
				PUSH_DATA(size_t, node->call.args->tuple.count - node->call.function->retType->function.args.count);
			}
			Cog_Node *arg = node->call.args->tuple.items[i];
			compileNode(this, arg, context);
			if (i >= node->call.function->retType->function.args.count)
			{
				size_t difference =
					i - node->call.function->retType->function.args.count;
				PUSH_OP(COG_OP_GC_ASSIGN);
				PUSH_DATA(size_t, difference);
			}
		}
		if (
			node->call.args->tuple.count <=
			node->call.function->retType->function.args.count &&
			node->call.function->retType->function.varArgItem
		) {
			PUSH_OP(COG_OP_GC_ALLOC);
			PUSH_DATA(size_t, 0);
		}

		compileNode(this, node->call.function, context);
		PUSH_OP(COG_OP_CALL);
		// if (node->call.args->tuple.count > node->call.function->retType->function.args.count)
		if (node->call.function->retType->function.varArgItem)
			PUSH_DATA(size_t, node->call.function->retType->function.args.count + 1);
		else
			PUSH_DATA(size_t, node->call.args->tuple.count);
		break;
	case COG_NODE_CHAR:
		da_append(&this->charConsts, node->charLit.value);
		PUSH_OP(COG_OP_CLOAD_CHAR);
		PUSH_DATA(size_t, this->charConsts.count - 1);
		break;
	case COG_NODE_STRING:
		PUSH_OP(COG_OP_GC_ALLOC);
		PUSH_DATA(size_t, node->stringLit.count);
		size_t i = 0;
		da_foreach(uint32_t, character, &node->stringLit)
		{
			da_append(&this->charConsts, *character);
			PUSH_OP(COG_OP_CLOAD_CHAR);
			PUSH_DATA(size_t, this->charConsts.count - 1);
			PUSH_OP(COG_OP_GC_ASSIGN);
			PUSH_DATA(size_t, i);
			i++;
		}
		break;
	case COG_NODE_REALLOC:
		compileNode(this, node->realloc.array, context);
		compileNode(this, node->realloc.newSize, context);
		compileNode(this, node->realloc.fillValue, context);
		PUSH_OP(COG_OP_GC_REALLOC);
		break;
	case COG_NODE_TOSTRING:
		compileNode(this, node->toString.value, context);
		switch (node->toString.value->retType->kind)
		{
		case COG_TYPE_INT:
			PUSH_OP(COG_OP_TOSTRING_INT);
			break;
		case COG_TYPE_UINT:
			PUSH_OP(COG_OP_TOSTRING_UINT);
			break;
		case COG_TYPE_FLOAT:
			PUSH_OP(COG_OP_TOSTRING_FLOAT);
			break;
		case COG_TYPE_BOOL:
			PUSH_OP(COG_OP_TOSTRING_BOOL);
			break;
		default:
			COG_PANIC("Unsupported type for stringification: %s",
				Cog_Type_toString(node->toString.value->retType));
			break;
		}
		break;
	case COG_NODE_ALIAS:
	case COG_NODE_PARAMETER:
	case COG_NODE_TUPLE:
	case COG_NODE_PUBLIC:
		Cog_comptimeMessage(COG_MESSAGE_ERROR, node->pos, "Illegal node");
		break;
	case COG_NODE_NAMESPACE:
		compileNode(this, node->namespace.value, context);
		break;
	case COG_NODE_IMPORT:
		{}
	}
	return resultSize;
}

static Cog_ChunkBuilder compileFunctionBody(const Cog_Node *tree)
{
	Cog_ChunkBuilder result = {0};
	Context context = {
		.type = CONT_FUNCTION,
	};
	compileNode(&result, tree, &context);
	da_foreach(size_t, ret, &context.function)
		*(size_t*)(result.instr.items + *ret) = result.instr.count - *ret;
	if (context.function.items)
		free(context.function.items);
	return result;
}
static Cog_ChunkBuilder compileImpl(const Cog_Node *tree, bool shouldFree)
{
	Cog_ChunkBuilder result = {0};
	Context context = {0};
	compileNode(&result, tree, &context);
	if (shouldFree)
		Cog_Node_free(tree);
	return result;
}
Cog_Chunk Cog_compile(const Cog_Node *tree)
{
	return Cog_ChunkBuilder_finalize(compileImpl(tree, true));
}
