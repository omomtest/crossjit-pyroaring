#include <Python.h>
#include <opcode.h>
#include "roaring.h"

typedef roaring_bitmap_t *(*CrossjitBitmap)(PyObject *);
typedef PyObject *(*CrossjitWrap)(roaring_bitmap_t *);

#if defined(PYJIT_PROVIDER_ABI_VERSION) && PYJIT_PROVIDER_ABI_VERSION == 4u && !defined(Py_GIL_DISABLED)
#include "generated_crossjit_execution.h"

static PyTypeObject *crossjit_type;
static CrossjitBitmap crossjit_bitmap;
static CrossjitWrap crossjit_wrap;
static const int crossjit_operations[] = {
    NB_OR,
    NB_AND,
    NB_XOR,
};
static roaring_bitmap_t *(*const crossjit_native[])(const roaring_bitmap_t *, const roaring_bitmap_t *) = {
    roaring_bitmap_or,
    roaring_bitmap_and,
    roaring_bitmap_xor,
};
static const size_t crossjit_operation_count = sizeof(crossjit_operations) / sizeof(*crossjit_operations);

struct PyJitGuardPlan {
    uint8_t count;
};
struct PyJitExecPlan {
    uint8_t count;
    CjExecutionPlan execution;
};
typedef struct {
    PyJitExecPlan plan;
    PyJitAssumption assumption;
    const PyJitValueRef *dependencies[PYJIT_REGION_MAX_LIVE_INS];
    uint8_t key;
} CrossjitContract;
typedef struct {
    const PyJitExecPlan *plan;
    roaring_bitmap_t *values[CJ_MAX_SLOTS];
} CrossjitContext;

static PyJitResult crossjit_recognize(const PyJitRecognizeRequest *request, PyJitRecognition *result) {
    if (request->kind != PYJIT_OPERATION_BINARY || request->operand_count != 2 ||
        request->result_count != 1 || request->has_keywords)
        return PYJIT_RESULT_MISS;
    for (uint8_t i = 0; i < 2; i++) {
        if (PyJit_ValueGetExactType(request->operands[i]) != crossjit_type)
            return PYJIT_RESULT_MISS;
    }
    for (size_t i = 0; i < crossjit_operation_count; i++) {
        if (request->operation == crossjit_operations[i]) {
            result->semantic_id = i + 1;
            return PYJIT_RESULT_HIT;
        }
    }
    return PYJIT_RESULT_MISS;
}

static PyJitResult crossjit_project(const PyJitRecognizeRequest *request,
    const PyJitRecognition *recognition, PyJitSemanticSummary *summary) {
    (void)request;
    if (!recognition->semantic_id || recognition->semantic_id > crossjit_operation_count)
        return PYJIT_RESULT_MISS;
    memset(summary, 0, sizeof(*summary));
    summary->struct_size = sizeof(*summary);
    summary->mutation = PYJIT_MUTATION_NONE;
    summary->result_alias = PYJIT_ALIAS_FRESH;
    summary->materialization = PYJIT_MATERIALIZATION_VIRTUALIZABLE;
    summary->replayability = PYJIT_REPLAYABLE;
    summary->may_raise = 1;
    summary->exact_result_type = crossjit_type;
    return PYJIT_RESULT_HIT;
}

static int crossjit_slot(const PyJitRegionView *region, uint8_t nodes, const PyJitValueRef *value) {
    uint32_t id = PyJit_ValueGetId(value);
    uint8_t count = PyJit_RegionGetInputCount(region);
    if (!id)
        return -1;
    for (uint8_t i = 0; i < count; i++) {
        if (PyJit_ValueGetId(PyJit_RegionGetInput(region, i)->value) == id)
            return i;
    }
    for (uint8_t i = 0; i < nodes; i++) {
        if (PyJit_ValueGetId(PyJit_NodeGetResult(PyJit_RegionGetNode(region, i), 0)) == id)
            return count + i;
    }
    return -1;
}

static PyJitResult crossjit_prepare(const PyJitRegionView *region, PyJitPrepareResult *result) {
    memset(result, 0, sizeof(*result));
    result->struct_size = sizeof(*result);
    result->decision = PYJIT_PREPARE_UNSUPPORTED_CONTRACT;
    uint8_t count = PyJit_RegionGetInputCount(region);
    uint8_t nodes = PyJit_RegionGetNodeCount(region);
    if (!count || count > CJ_MAX_INPUTS || nodes < 2 || nodes > CJ_MAX_NODES ||
        PyJit_RegionGetResultCount(region) != 1)
        return PYJIT_RESULT_HIT;
    CjExecutionDescription description = {};
    description.input_count = count;
    description.value_count = count + nodes;
    description.stage_count = nodes;
    description.capability_count = nodes;
    for (uint8_t i = 0; i < description.value_count; i++) {
        description.values[i].kind = i < count ? CJ_INPUT_VALUE : CJ_TEMPORARY_VALUE;
        description.values[i].storage_class = 1;
    }
    for (uint8_t i = 0; i < count; i++) {
        if (PyJit_ValueGetExactType(PyJit_RegionGetInput(region, i)->value) != crossjit_type)
            return PYJIT_RESULT_HIT;
    }
    for (uint8_t i = 0; i < nodes; i++) {
        const PyJitNodeRef *node = PyJit_RegionGetNode(region, i);
        uint64_t operation = PyJit_NodeGetSemanticId(node);
        if (!operation || operation > crossjit_operation_count ||
            PyJit_NodeGetOperandCount(node) != 2 || PyJit_NodeGetResultCount(node) != 1)
            return PYJIT_RESULT_HIT;
        int left = crossjit_slot(region, i, PyJit_NodeGetOperand(node, 0));
        int right = crossjit_slot(region, i, PyJit_NodeGetOperand(node, 1));
        if (left < 0 || right < 0)
            return PYJIT_RESULT_HIT;
        CjStageDescriptor *stage = &description.stages[i];
        stage->kind = CJ_BACKEND_STAGE;
        stage->capability = i;
        stage->input_count = 2;
        stage->inputs[0] = (uint8_t)left;
        stage->inputs[1] = (uint8_t)right;
        stage->output = count + i;
        stage->after = i ? UINT32_C(1) << (i - 1) : 0;
        description.capabilities[i].binding = (uint16_t)(operation - 1);
        description.capabilities[i].input_count = 2;
    }
    int output = crossjit_slot(region, nodes, PyJit_RegionGetResult(region, 0)->value);
    if (output != count + nodes - 1)
        return PYJIT_RESULT_HIT;
    description.output_value = (uint8_t)output;
    description.values[output].kind = CJ_OUTPUT_VALUE;
    CjExecutionPlan execution;
    if (!cj_synthesize_plan(&description, &execution))
        return PYJIT_RESULT_HIT;
    CrossjitContract *contract = (CrossjitContract *)PyMem_Calloc(1, sizeof(*contract));
    if (!contract) {
        PyErr_NoMemory();
        return PYJIT_RESULT_ERROR;
    }
    contract->plan.count = count;
    contract->plan.execution = execution;
    for (uint8_t i = 0; i < count; i++)
        contract->dependencies[i] = PyJit_RegionGetInput(region, i)->value;
    contract->key = 1;
    contract->assumption.kind = 1;
    contract->assumption.dependencies = contract->dependencies;
    contract->assumption.dependency_count = count;
    contract->assumption.semantic_property_mask = PYJIT_SEMANTIC_PROPERTY_MASK;
    contract->assumption.canonical_key = &contract->key;
    contract->assumption.canonical_key_size = 1;
    result->decision = PYJIT_PREPARE_ACCEPT;
    result->contract = contract;
    result->contract_size = sizeof(*contract);
    result->assumptions = &contract->assumption;
    result->assumption_count = 1;
    return PYJIT_RESULT_HIT;
}

static PyJitResult crossjit_lower_guards(const PyJitSpecializationView *view, PyJitGuardPlan **result) {
    if (!view->contract || view->contract_size != sizeof(CrossjitContract) || view->assumption_count != 1)
        return PYJIT_RESULT_MISS;
    const CrossjitContract *contract = (const CrossjitContract *)view->contract;
    const PyJitAssumption *assumption = &view->assumptions[0];
    if (assumption->kind != 1 || assumption->dependency_count != contract->plan.count ||
        assumption->canonical_key_size != 1 || !assumption->canonical_key ||
        *(const uint8_t *)assumption->canonical_key != 1 ||
        assumption->semantic_property_mask != PYJIT_SEMANTIC_PROPERTY_MASK)
        return PYJIT_RESULT_MISS;
    for (uint8_t i = 0; i < assumption->dependency_count; i++) {
        if (PyJit_ValueGetId(assumption->dependencies[i]) != PyJit_ValueGetId(contract->dependencies[i]))
            return PYJIT_RESULT_MISS;
    }
    PyJitGuardPlan *plan = (PyJitGuardPlan *)PyMem_Malloc(sizeof(*plan));
    if (!plan) {
        PyErr_NoMemory();
        return PYJIT_RESULT_ERROR;
    }
    plan->count = contract->plan.count;
    *result = plan;
    return PYJIT_RESULT_HIT;
}

static PyJitResult crossjit_lower_region(const PyJitSpecializationView *view, PyJitExecPlan **result) {
    if (!view->contract || view->contract_size != sizeof(CrossjitContract))
        return PYJIT_RESULT_MISS;
    PyJitExecPlan *plan = (PyJitExecPlan *)PyMem_Malloc(sizeof(*plan));
    if (!plan) {
        PyErr_NoMemory();
        return PYJIT_RESULT_ERROR;
    }
    *plan = ((const CrossjitContract *)view->contract)->plan;
    *result = plan;
    return PYJIT_RESULT_HIT;
}

static PyJitResult crossjit_check(uint8_t count, PyObject *const *inputs, Py_ssize_t input_count) {
    if (input_count != count)
        return PYJIT_RESULT_MISS;
    for (uint8_t i = 0; i < count; i++) {
        if (!inputs[i] || Py_TYPE(inputs[i]) != crossjit_type)
            return PYJIT_RESULT_MISS;
        roaring_bitmap_t *bitmap = crossjit_bitmap(inputs[i]);
        if (!bitmap || roaring_bitmap_get_copy_on_write(bitmap))
            return PYJIT_RESULT_MISS;
    }
    return PYJIT_RESULT_HIT;
}

static PyJitResult crossjit_run_guards(PyJitGuardPlan *plan, PyObject *const *inputs, Py_ssize_t count) {
    return crossjit_check(plan->count, inputs, count);
}

static void crossjit_release(void *opaque, uint32_t mask) {
    CrossjitContext *context = (CrossjitContext *)opaque;
    uint8_t end = context->plan->count + context->plan->execution.stage_count;
    for (uint8_t i = context->plan->count; i < end; i++) {
        if ((mask & (UINT32_C(1) << i)) && context->values[i]) {
            roaring_bitmap_free(context->values[i]);
            context->values[i] = NULL;
        }
    }
}

static CjExecStatus crossjit_invoke(void *opaque, uint8_t stage_id, uint16_t binding) {
    CrossjitContext *context = (CrossjitContext *)opaque;
    const CjStageDescriptor *stage = &context->plan->execution.stages[stage_id];
    roaring_bitmap_t *bitmap = crossjit_native[binding](
        context->values[stage->inputs[0]], context->values[stage->inputs[1]]);
    if (!bitmap) {
        PyErr_NoMemory();
        return CJ_EXEC_ERROR;
    }
    context->values[stage->output] = bitmap;
    return CJ_EXEC_OK;
}

static PyJitResult crossjit_run_region(PyJitExecPlan *plan, PyObject *const *inputs,
    Py_ssize_t count, PyObject **result) {
    *result = NULL;
    if (crossjit_check(plan->count, inputs, count) != PYJIT_RESULT_HIT)
        return PYJIT_RESULT_MISS;
    CrossjitContext context = {};
    context.plan = plan;
    for (uint8_t i = 0; i < plan->count; i++)
        context.values[i] = crossjit_bitmap(inputs[i]);
    const CjExecutionBridge bridge = {NULL, crossjit_invoke, crossjit_release};
    CjExecStatus status = cj_execute_plan(&plan->execution, &bridge, &context);
    PyObject *output = NULL;
    if (status == CJ_EXEC_OK) {
        uint8_t slot = plan->execution.output_value;
        output = crossjit_wrap(context.values[slot]);
        if (output)
            context.values[slot] = NULL;
    }
    crossjit_release(&context, UINT32_MAX);
    if (!output)
        return PYJIT_RESULT_ERROR;
    *result = output;
    return PYJIT_RESULT_HIT;
}

static void crossjit_destroy_contract(void *contract) {
    PyMem_Free(contract);
}
static void crossjit_destroy_guards(PyJitGuardPlan *plan) {
    PyMem_Free(plan);
}
static void crossjit_destroy_execution(PyJitExecPlan *plan) {
    PyMem_Free(plan);
}

static int crossjit_register(PyTypeObject *type, CrossjitBitmap bitmap, CrossjitWrap wrap) {
    static PyJitProviderKey keys[sizeof(crossjit_operations) / sizeof(*crossjit_operations)];
    static PyJitProviderSpec spec = {};
    if (PyInterpreterState_GetID(PyInterpreterState_Get()) != 0)
        return 0;
    if (crossjit_type)
        return 0;
    crossjit_type = (PyTypeObject *)Py_NewRef((PyObject *)type);
    crossjit_bitmap = bitmap;
    crossjit_wrap = wrap;
    for (size_t i = 0; i < crossjit_operation_count; i++) {
        keys[i].kind = PYJIT_KEY_BINARY;
        keys[i].operation = crossjit_operations[i];
        keys[i].left_type = type;
        keys[i].right_type = type;
    }
    spec.abi_version = PYJIT_PROVIDER_ABI_VERSION;
    spec.struct_size = sizeof(spec);
    spec.name = "pyroaring";
    spec.keys = keys;
    spec.key_count = crossjit_operation_count;
    spec.recognize = crossjit_recognize;
    spec.project_semantics = crossjit_project;
    spec.prepare_region = crossjit_prepare;
    spec.lower_guards = crossjit_lower_guards;
    spec.lower_region = crossjit_lower_region;
    spec.run_guards = crossjit_run_guards;
    spec.run_region = crossjit_run_region;
    spec.destroy_contract = crossjit_destroy_contract;
    spec.destroy_guard_plan = crossjit_destroy_guards;
    spec.destroy_exec_plan = crossjit_destroy_execution;
    if (PyJit_RegisterProvider(&spec) < 0) {
        PyObject *error = PyErr_GetRaisedException();
        if (PyJit_UnregisterProvider(&spec) < 0)
            PyErr_Clear();
        PyErr_SetRaisedException(error);
        return -1;
    }
    return 0;
}
#else
static int crossjit_register(PyTypeObject *type, CrossjitBitmap bitmap, CrossjitWrap wrap) {
    (void)type;
    (void)bitmap;
    (void)wrap;
    return 0;
}
#endif
