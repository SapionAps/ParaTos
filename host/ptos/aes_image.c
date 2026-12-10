#include <stdlib.h>
#include <string.h>

#include "aes_image.h"
#include "aes_host.h"
#include "host.h"
#include "native.h"
#include "guest.h"
#include "mman.h"
#include "m68k.h"

extern const uint8_t paratos_aes_image_start[], paratos_aes_image_end[];

enum { AES_STACK_MAX = (AES_IMAGE_LIMIT - AES_IMAGE_BASE) / AES_STACK_SLOT };

static uint32_t entry, return_trap, text_end, readonly_end, state_size, mapped_size;
static uint32_t stack_base, stack_count, stack_owner, live_stacks;
enum aes_stack_bank { AES_USER_STACK, AES_INTERRUPT_STACK, AES_MASTER_STACK, AES_STACK_BANKS };
static struct aes_stack {
	uint32_t owner, caller_sp, continuation, alternate_top;
	struct aes_stack *caller, *previous;
	enum aes_stack_bank bank;
	int unwind;
	int in_use;
} stacks[AES_STACK_MAX], *instruction_stack;
static m68k_register_t instruction_sp;
static struct aes_state {
	struct aes_state *next;
	uint32_t owner;
	struct aes_stack *invocation[AES_STACK_BANKS];
	uint8_t contents[];
} *states, *active;

static uint32_t word(unsigned index)
{
	const uint8_t *p = paratos_aes_image_start + index * 4;
	return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static void reset_state(void)
{
	uint8_t *destination = (uint8_t *)(uintptr_t)readonly_end;
	uint32_t offset = readonly_end - AES_IMAGE_BASE;
	uint32_t data = word(6) - readonly_end;
	memcpy(destination, paratos_aes_image_start + offset, data);
	memset(destination + data, 0, state_size - data);
}

int32_t ptos_aes_image_load(void)
{
	size_t bytes = (uintptr_t)paratos_aes_image_end - (uintptr_t)paratos_aes_image_start;
	if (bytes < AES_IMAGE_HEADER_BYTES || bytes > AES_IMAGE_LIMIT - AES_IMAGE_BASE)
		return PTOS_EPLFMT;
	uint32_t begin = word(2), start = word(3), code_end = word(4);
	uint32_t read_end = word(5), data_end = word(6), bss = word(7), end = word(8), finish = word(9);
	if (word(0) != AES_IMAGE_MAGIC || word(1) != AES_IMAGE_VERSION ||
		begin != AES_IMAGE_BASE || start < begin + AES_IMAGE_HEADER_BYTES ||
		(start & 1) || start >= code_end || code_end > read_end ||
		(finish & 1) || finish <= start || finish >= code_end ||
		(read_end & (AES_IMAGE_PAGE - 1)) || read_end > data_end ||
		data_end > bss || bss > end || end > AES_IMAGE_END_MAX || data_end - begin != bytes)
		return PTOS_EPLFMT;
	uint32_t length = AES_IMAGE_LIMIT - begin;
	int32_t r = ptos_map(begin,length);
	if (r < 0) return r;
	if ((uint32_t)r != begin) {
		ptos_unmap(r,length);
		return PTOS_EIMBA;
	}
	memcpy((void *)(uintptr_t)begin,paratos_aes_image_start,bytes);
	r = ptos_call(GEMDOS_MPROT,begin,read_end - begin,PROT_READ,0);
	if (r < 0) {
		ptos_unmap(begin,length);
		return r;
	}
	entry = start;
	return_trap = finish;
	text_end = code_end;
	readonly_end = read_end;
	state_size = end - read_end;
	stack_base = (end + AES_IMAGE_PAGE - 1) & ~(AES_IMAGE_PAGE - 1);
	stack_count = (AES_IMAGE_LIMIT - stack_base) / AES_STACK_SLOT;
	mapped_size = length;
	return 0;
}

void ptos_aes_image_unload(void)
{
	while (states) {
		struct aes_state *next = states->next;
		ptos_aes_host_drop(states->owner);
		ptos_aes_vdi_drop(states->owner);
		free(states);
		states = next;
	}
	active = NULL;
	if (mapped_size) ptos_unmap(AES_IMAGE_BASE,mapped_size);
	mapped_size = 0;
	entry = 0;
	return_trap = 0;
	stack_count = live_stacks = stack_owner = 0;
	instruction_stack = NULL;
	memset(stacks,0,sizeof(stacks));
}

int ptos_aes_image_access(uint32_t address, uint32_t length, int writing)
{
	uint32_t low = writing ? readonly_end : AES_IMAGE_BASE;
	uint32_t end = readonly_end + state_size;
	return mapped_size && address >= low && address < end && length <= end - address;
}

static uint32_t stack_top(unsigned slot)
{
	return stack_base + (slot + 1) * AES_STACK_SLOT;
}

static struct aes_stack *owned_stack(uint32_t address, uint32_t owner, uint32_t *top)
{
	if (address < stack_base) return NULL;
	unsigned slot = (address - stack_base) / AES_STACK_SLOT;
	if (slot >= stack_count || !stacks[slot].in_use || stacks[slot].owner != owner)
		return NULL;
	*top = stack_top(slot);
	return address >= *top - AES_STACK_BYTES ? &stacks[slot] : NULL;
}

uint32_t ptos_aes_stack_bytes(uint32_t address)
{
	uint32_t top;
	return owned_stack(address,ptos_process,&top) ? top - address : 0;
}

/* SP may point one byte past the usable stack when the frame is empty. */
static struct aes_stack *stack_at_sp(uint32_t sp)
{
	uint32_t top;
	struct aes_stack *stack = sp ? owned_stack(sp - 1,ptos_process,&top) : NULL;
	return stack ? stack : owned_stack(sp,ptos_process,&top);
}

static int contains_sp(const struct aes_stack *stack, uint32_t sp)
{
	uint32_t top = stack_top(stack - stacks);
	return sp >= top - AES_STACK_BYTES && sp <= top;
}

static enum aes_stack_bank current_bank(void)
{
	uint32_t sr = m68k_get_reg(NULL,M68K_REG_SR);
	return !(sr & 0x2000) ? AES_USER_STACK :
		(sr & 0x1000) ? AES_MASTER_STACK : AES_INTERRUPT_STACK;
}

static int on_alternate_stack(const struct aes_stack *stack, uint32_t sp)
{
	return stack->alternate_top && sp <= stack->alternate_top &&
		ptos_stack_allocation_contains(stack->alternate_top,sp);
}

static struct aes_stack *current_invocation(uint32_t sp, enum aes_stack_bank bank)
{
	struct aes_stack *physical = stack_at_sp(sp);
	if (physical || !active) return physical;
	struct aes_stack *invocation = active->invocation[bank];
	return invocation && on_alternate_stack(invocation,sp) ? invocation : NULL;
}

static int is_stack_handoff(void)
{
	uint32_t opcode = m68k_get_reg(NULL,M68K_REG_IR);
	/* MOVEA.L and simple, non-A7-relative LEA instructions can select
	 * another stack. A7-relative LEA is also used to grow a frame. */
	if ((opcode & 0xffc0) == 0x2e40) return 1;
	uint32_t mode = (opcode >> 3) & 7, reg = opcode & 7;
	return (opcode & 0xffc0) == 0x4fc0 &&
		(((mode == 2 || mode == 5) && reg != 7) || (mode == 7 && reg <= 1));
}

static int caller_contains_sp(const struct aes_stack *stack, uint32_t sp)
{
	if (stack->caller)
		return contains_sp(stack->caller,sp) || on_alternate_stack(stack->caller,sp);
	return ptos_stack_allocation_contains(stack->caller_sp,sp) ||
		(ptos_super_stack_contains(stack->caller_sp) && ptos_super_stack_contains(sp));
}

static void release_stack(struct aes_stack *stack)
{
	if (active && active->owner == stack->owner &&
		active->invocation[stack->bank] == stack)
		active->invocation[stack->bank] = stack->previous;
	if (stack->owner == stack_owner) live_stacks--;
	stack->in_use = 0;
}

void ptos_aes_stack_check(void)
{
	struct aes_stack *stack = instruction_stack;
	if (!stack) return;
	if (stack->owner != ptos_process) {
		instruction_stack = NULL;
		return;
	}
	uint32_t sp = m68k_get_reg(NULL,instruction_sp);
	if (contains_sp(stack,sp)) return;

	/* An explicit handoff keeps the callback live, even if a signal
	 * handler returned to the callback with an unwind still pending. */
	if (is_stack_handoff() && ptos_stack_allocation_contains(sp,sp)) {
		stack->alternate_top = sp;
		instruction_stack = NULL;
		return;
	}

	/* Like classic TOS, USERDEF runs on a private AES stack. A plain
	 * longjmp cannot leave it. Explicit Psigreturn permits a signal
	 * unwind once SP reaches a live caller. */
	if (stack->unwind) {
		struct aes_stack *outer = stack;
		while (outer && !caller_contains_sp(outer,sp))
			outer = outer->caller;
		if (outer) {
			struct aes_stack *keep = outer->caller;
			while (stack != keep) {
				release_stack(stack);
				stack = stack->caller;
			}
			instruction_stack = NULL;
			return;
		}
	}
	ptos_fault(sp, "AES stack pointer outside its slot");
}

void ptos_aes_instruction_end(void)
{
	ptos_aes_stack_check();
	instruction_stack = NULL;
}

void ptos_aes_instruction(void)
{
	ptos_aes_instruction_end();
	if (!live_stacks) return;
	uint32_t sp = m68k_get_reg(NULL,M68K_REG_SP);
	instruction_stack = stack_at_sp(sp);
	if (instruction_stack) {
		instruction_stack->alternate_top = 0;
		static const m68k_register_t registers[AES_STACK_BANKS] = {
			M68K_REG_USP, M68K_REG_ISP, M68K_REG_MSP
		};
		instruction_sp = registers[current_bank()];
	}
}

void ptos_aes_signal_unwind(void)
{
	for (struct aes_stack *stack = current_invocation(m68k_get_reg(NULL,M68K_REG_SP),current_bank());
		stack && stack->continuation; stack = stack->caller)
		stack->unwind = 1;
}

static struct aes_stack *find_stack(uint32_t owner, uint32_t *top)
{
	unsigned slot = stack_count;
	for (unsigned i = 0; i < stack_count; i++) {
		if (stacks[i].in_use) continue;
		if (stacks[i].owner == owner) {
			slot = i;
			break;
		}
		if (slot == stack_count || (!stacks[i].owner && stacks[slot].owner))
			slot = i;
	}
	if (slot == stack_count) return NULL;
	*top = stack_top(slot);
	return &stacks[slot];
}

static void assign_stack(struct aes_stack *stack, uint32_t top, uint32_t owner)
{
	if (owner && stack->owner != owner)
		memset((void *)(uintptr_t)(top - AES_STACK_BYTES),0,AES_STACK_BYTES);
	*stack = (struct aes_stack){.owner = owner, .in_use = 1};
	if (owner && owner == stack_owner) live_stacks++;
}

int32_t ptos_aes_reserve_supervisor(uint32_t sp, uint32_t *reserved)
{
	uint32_t top;
	*reserved = 0;
	if (!(sp && owned_stack(sp-1,ptos_process,&top)) && !owned_stack(sp,ptos_process,&top))
		return 0;
	/* The interrupted caller can have live data even below its saved SP. */
	struct aes_stack *stack = find_stack(0,reserved);
	if (!stack) return PTOS_ENSMEM;
	assign_stack(stack,*reserved,0);
	return 0;
}

void ptos_aes_finish_supervisor(uint32_t reserved, uint32_t owner)
{
	if (!reserved) return;
	struct aes_stack *stack = &stacks[(reserved - stack_base - 1) / AES_STACK_SLOT];
	if (owner) assign_stack(stack,reserved,owner);
	else *stack = (struct aes_stack){0};
}

void ptos_aes_select(uint32_t image)
{
	if (stack_owner != image) {
		instruction_stack = NULL;
		stack_owner = image;
		live_stacks = 0;
		for (unsigned slot = 0; slot < stack_count; slot++)
			if (stacks[slot].in_use && stacks[slot].owner == image) live_stacks++;
	}
	if (!entry || (active && active->owner == image)) return;
	if (active) memcpy(active->contents,(void *)(uintptr_t)readonly_end,state_size);
	active = NULL;
	for (struct aes_state *s = states; s; s = s->next)
		if (s->owner == image) { active = s; break; }
	if (active) memcpy((void *)(uintptr_t)readonly_end,active->contents,state_size);
	else reset_state();
}

int ptos_aes_redirect(void)
{
	if (!entry) return 0;
	uint32_t top;
	struct aes_stack *stack = find_stack(ptos_process,&top);
	if (!stack) {
		m68k_set_reg(M68K_REG_D0,PTOS_ENSMEM);
		return 1;
	}
	ptos_aes_select(ptos_process);
	if (!active) {
		active = malloc(sizeof(*active) + state_size);
		if (!active) {
			m68k_set_reg(M68K_REG_D0,PTOS_ENSMEM);
			return 1;
		}
		active->owner = ptos_process;
		memset(active->invocation,0,sizeof(active->invocation));
		active->next = states;
		states = active;
	}
	/* Keep live stacks at distinct addresses when the emulator switches tasks.
	 * Clear reused storage on image changes, without copying on every trap. */
	uint32_t caller_sp = m68k_get_reg(NULL,M68K_REG_SP);
	enum aes_stack_bank bank = current_bank();
	struct aes_stack *caller = current_invocation(caller_sp,bank);
	assign_stack(stack,top,ptos_process);
	stack->caller_sp = caller_sp;
	stack->continuation = m68k_get_reg(NULL,M68K_REG_PC);
	stack->caller = caller;
	stack->bank = bank;
	stack->previous = active->invocation[bank];
	active->invocation[bank] = stack;
	m68k_set_reg(M68K_REG_SP,top);
	m68k_set_reg(M68K_REG_PC,entry);
	return 1;
}

int ptos_aes_return(void)
{
	if (!return_trap || m68k_get_reg(NULL,M68K_REG_PPC) != return_trap) return 0;
	uint32_t sp = m68k_get_reg(NULL,M68K_REG_SP);
	if (sp <= stack_base) ptos_fault(sp, "invalid AES return stack");
	unsigned slot = (sp - stack_base - 1) / AES_STACK_SLOT;
	if (slot >= stack_count || sp != stack_top(slot) ||
		!stacks[slot].in_use || stacks[slot].owner != ptos_process || !stacks[slot].continuation)
		ptos_fault(sp, "invalid AES return stack");
	struct aes_stack *stack = &stacks[slot];
	/* The private return trap leaves the AES result in D0. */
	m68k_set_reg(M68K_REG_SP,stack->caller_sp);
	m68k_set_reg(M68K_REG_PC,stack->continuation);
	release_stack(stack);
	return 1;
}

int ptos_aes_host_pc(void)
{
	uint32_t pc = m68k_get_reg(NULL,M68K_REG_PPC);
	return entry && active && active->owner == ptos_process && pc >= entry && pc < text_end;
}

void ptos_aes_drop(uint32_t image)
{
	if (instruction_stack && instruction_stack->owner == image) instruction_stack = NULL;
	for (unsigned slot = 0; slot < stack_count; slot++)
		if (stacks[slot].owner == image) {
			if (stacks[slot].in_use) release_stack(&stacks[slot]);
			stacks[slot] = (struct aes_stack){0};
		}
	for (struct aes_state **p = &states; *p; p = &(*p)->next) {
		struct aes_state *s = *p;
		if (s->owner != image) continue;
		ptos_aes_host_drop(image);
		ptos_aes_vdi_drop(image);
		if (s == active) active = NULL;
		*p = s->next;
		free(s);
		break;
	}
}
