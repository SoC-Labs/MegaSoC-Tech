#include "uart_stdout.h"
#include "system.h"
#include "sys_memory_map.h"
#include "sys_intr_map.h"
#include "system_level_functions.h"
#include <stdio.h>
#include "gic400.h"
#include "CMSDK.h"
#include "string.h"
#include "megasoc_resetctrl.h"

static volatile char string_in[64];
static volatile char string_in1[64];
static volatile int rx_idx = 0;

static int test_uart_addr_rw (void)
 {
    int errors = 0;
    printf("Test: UART address R/W\n");
    uint32_t ctrl_st = CMSDK_UART0->CTRL;
    uint32_t baud_st = CMSDK_UART0->BAUDDIV;

    //initialise with known state
    CMSDK_UART0->CTRL = 0;
    CMSDK_UART0->BAUDDIV = 27;

    if (CMSDK_UART0->BAUDDIV != 27){
        printf("Error: Read/Write Failed\n");
        errors++;
    }

    //Enable TX and read back
    CMSDK_UART0->CTRL = CMSDK_UART_CTRL_TXEN_Msk;
    if ((CMSDK_UART0->CTRL & (CMSDK_UART_CTRL_TXEN_Msk | CMSDK_UART_CTRL_RXEN_Msk)) != CMSDK_UART_CTRL_TXEN_Msk) {
        printf("Error: TXEN bit is not set properly\n");
        errors++;
    }

    //Read STATE
    (void)CMSDK_UART0->STATE;

    //Restore
    CMSDK_UART0->CTRL = ctrl_st;
    CMSDK_UART0->BAUDDIV = baud_st;

    return errors;
 }
/*
 //Reset test
 static int test_uart_reset_values(void){
    int errors = 0;
    printf(" Test: UART Reset\n q");
    // write some data in the registers
    CMSDK_UART0->CTRL = CMSDK_UART_CTRL_RXEN_Msk | CMSDK_UART_CTRL_TXEN_Msk;
    CMSDK_UART0->BAUDDIV = 0x123;
    CMSDK_UART0->INTCLEAR = 0xFF;

    //call function system software reset////////////////////   !!!yet to be implemented.
    MEGASOC_RESETCTRL->RESET_REQ = RESET_REQ_SWRESET_Msk;
    if (CMSDK_UART0->CTRL != 0x00){
        printf ("Problem with UART CTRL register after reset\n");
        errors++;
    }
    if (CMSDK_UART0->BAUDDIV != 0x00){
        printf("problem with UART CTRL register after reset\n");
        errors++;
    }
    if (CMSDK_UART0->INTSTATUS!= 0X00){
        printf("problem with intstatus not default after reset\n");
        errors++;
    }
    return errors;
 }
*/
/*
 /// Have to check this implementation
 static int test_uart_baud_ticks(void){
    int errors = 0;
    printf("Test: UART baud ticks\n");
    const uint32_t divs[] = {10,20,40};

    for (int i=0; i < 3; i++){
        CMSDK_UART0->CTRL = 0;
        CMSDK_UART0->BAUDDIV = divs[i];
        CMSDK_UART0->INTCLEAR = 0xFF;

        //enbale TX bit
        CMSDK_UART0->CTRL = CMSDK_UART_CTRL_TXEN_Msk;
        //Wait for sometime till TX is not full
        uint32_t timeout = 100000;
        while ((CMSDK_UART0->STATE & CMSDK_UART_STATE_TXBF_Msk) && --timeout) {}
        if (!timeout){
            printf("Error: UART0 TX buffer never became full (baud test %d)\n", i);
            errors++;
            continue;
        }

        CMSDK_UART0-> DATA = 0XA5;

        timeout = 200000;
        while ((CMSDK_UART0->STATE & CMSDK_UART_STATE_TXBF_Msk) && --timeout) {}
        if (!timeout){
            printf("Error: UART0 TX buffer never cleared (baud test %d)\n", i);
            errors++;  
        }
        
    }

    return errors;
 }
*/

  static void UART1_RX_IRQ(int id, int src){ (void)id; (void)src;
    char c = CMSDK_UART1->DATA;
    if (rx_idx < 63) string_in[rx_idx++] = c;      // bounded: a flood must not overrun the buffer
    CMSDK_UART1->INTCLEAR = 0xFF;
 }

 static void UART0_RX_IRQ(int id, int src){ (void)id; (void)src;
    char c = CMSDK_UART0->DATA;
    if (rx_idx < 63) string_in1[rx_idx++] = c;
    CMSDK_UART0->INTCLEAR = 0xFF;
 }


 /* UART0 is the console. TXBF clear only says the holding register is free: the character in the shift
    register still needs one frame (87 us at 115200). Wait for it before UART0 is reconfigured, or the last
    character of the previous line goes out at the new rate and is lost. ~2 ms at 20 MHz. */
 static void console_drain(void)
 {
    while (CMSDK_UART0->STATE & CMSDK_UART_STATE_TXBF_Msk) {;}
    for (volatile int t = 0; t < 4000; t++) {;}
 }

 //Bi-directional loopbacks with IRQ's
 static int test_uart_loopback_both_directions(void){
    int errors = 0;


    rx_idx = 0;

    printf("Test: UART Loopback both directions\n");
    //Case 1: UART0 TX --> UART1 RX
    printf("UART0 TX --> UART1 RX");
    gic_initialise_intr(UART1_RX_INTR, 0, 1, 0);
    gic_install_handler(UART1_RX_INTR, &UART1_RX_IRQ);
    gic_enable_interrupt(UART1_RX_INTR);

    char* string_out = "Hello UART\n";
    int len = strlen(string_out);
    //configuring UARTs. UART1 RX is wired to UART0 TX (loopback): let the console text above leave UART0
    //before the receiver is enabled, or UART1 locks on to the middle of a character and loses framing.
    uint32_t baud_console = CMSDK_UART0->BAUDDIV;
    console_drain();
    CMSDK_UART0->CTRL = 0;
    CMSDK_UART1->CTRL = 0;
    CMSDK_UART0->BAUDDIV = 10;
    CMSDK_UART1->BAUDDIV = 10;
    CMSDK_UART0->INTCLEAR = 0xFF;
    CMSDK_UART1->INTCLEAR = 0xFF;

    CMSDK_UART0->CTRL = CMSDK_UART_CTRL_TXEN_Msk;
    CMSDK_UART1->CTRL = CMSDK_UART_CTRL_RXEN_Msk | CMSDK_UART_CTRL_RXIRQEN_Msk;

    enable_irq();

    for (int i = 0; i < len; i++){
        //Wait till TX buffer is full
        while (CMSDK_UART0->STATE & CMSDK_UART_STATE_TXBF_Msk) {;}
        CMSDK_UART0->DATA = (uint8_t)string_out[i];
        // Wait for the RX interrupt to have stored this character. Not WFI: with code fetched from
        // flash the interrupt can arrive before the WFI is reached (first iteration), and a WFI
        // entered after its interrupt has already been taken sleeps for ever (seen on the board).
        uint32_t t = 2000000;
        while ((rx_idx <= i) && --t) {;}
        if (!t) { printf("Error: UART1 RX interrupt timeout at char %d\n", i); errors++; break; }
    }

    // UART0 TX is looped into UART1 RX: stop the receiver and its interrupt BEFORE printing, or every
    // console byte (sent at the console rate, received at divider 10) raises an RX interrupt and the
    // handler floods string_in (observed: >600 interrupts, memory corruption, hang).
    gic_disable_interrupt(UART1_RX_INTR);
    CMSDK_UART1->CTRL = 0;
    CMSDK_UART1->INTCLEAR = 0xFF;
    string_in[len] = 0;
    CMSDK_UART0->BAUDDIV = baud_console;              // results at the console rate
    printf("From UART0 to UART1: %s\n", (const char *)string_in);
    for (int i = 0; i < len; i++){
        if(string_in[i] != string_out[i]){
            printf("Error: UART1 Received missing data from UART0\n");
            errors++;
        }
    }


    //case 2: UART1 TX --> UART0 RX
    printf("UART1 TX --> UART0 RX");
    char* string_out1 = "Goodbye UART\n";
    int len_out = strlen(string_out1);

    gic_initialise_intr(UART0_RX_INTR, 0, 1, 0);
    gic_install_handler(UART0_RX_INTR, &UART0_RX_IRQ);
    gic_enable_interrupt(UART0_RX_INTR);

    console_drain();                               // let "UART1 TX --> UART0 RX" leave the console first
    CMSDK_UART0->CTRL = 0;
    CMSDK_UART1->CTRL = 0;
    CMSDK_UART0->BAUDDIV = 10;
    CMSDK_UART1->BAUDDIV = 10;
    
    

    CMSDK_UART1->CTRL = CMSDK_UART_CTRL_TXEN_Msk; //Tx
    rx_idx = 0;
    CMSDK_UART0->CTRL = CMSDK_UART_CTRL_TXEN_Msk | CMSDK_UART_CTRL_RXEN_Msk | CMSDK_UART_CTRL_RXIRQEN_Msk; //RX + RXIRQ; UART0 is also the console: keep TX on

    for (int i = 0; i < len_out; i++){
        //WAIT FOR BUFFER TO FILL
        while (CMSDK_UART1->STATE & CMSDK_UART_STATE_TXBF_Msk) {;}
        CMSDK_UART1->DATA = (uint8_t) string_out1[i];
        uint32_t t = 2000000;                           // see case 1: poll, no WFI
        while ((rx_idx <= i) && --t) {;}
        if (!t) { printf("Error: UART0 RX interrupt timeout at char %d\n", i); errors++; break; }
    }

    gic_disable_interrupt(UART0_RX_INTR);
    CMSDK_UART1->CTRL = 0;
    CMSDK_UART0->CTRL = CMSDK_UART_CTRL_TXEN_Msk;      // console only; RX + RX IRQ off before printing
    CMSDK_UART0->INTCLEAR = 0xFF;
    string_in1[len_out] = 0;
    CMSDK_UART0->BAUDDIV = baud_console;
    printf("From UART1 to UART0: %s\n", (const char *)string_in1);
    for (int i = 0; i < len_out; i++){
        if(string_in1[i] != string_out1[i]){
            printf("Error: UART0 Received missing data from UART1\n");
            errors++;
        }
    }
     CMSDK_UART0->CTRL = CMSDK_UART_CTRL_TXEN_Msk | CMSDK_UART_CTRL_RXEN_Msk;   // console back to TX+RX

     return errors;
 }



 // TX overrun: UART0 (the console). The two bytes left in the UART afterwards reach the console as
 // glitch frames at divider 10; nothing is printed until the console rate is restored.
 //
 // The overrun must not depend on how fast the three writes follow each other. With the transmitter
 // idle the UART moves the first byte from the holding register into the shift register on the next
 // PCLK (tx_buf_clear), so the second write finds the register free; the third write overruns only
 // while the second byte still waits for the first to be shifted out. At divider 10 that is one frame
 // of about 160 PCLK. Three consecutive stores meet that when nothing stalls the CPU between them,
 // but an instruction fetch from flash can take longer, and the test then failed or passed with the
 // position of the code in memory (MBT-66, seen on the HAPS-SX with the CPU caches on). The writes are
 // therefore done at the slowest baud rate: the transmitter waits up to 65535 PCLK for its first baud
 // tick, with the first byte in the shift register and TXD still idle, and the holding register stays
 // full for that time and for the frame of 160 ticks that follows.
 static int test_uart_tx_overrun (void){
    int errors = 0;
    int not_set = 0, stuck = 0;
    printf("Test: UART TX overrun\n");
    uint32_t baud_console = CMSDK_UART0->BAUDDIV;
    console_drain();
    CMSDK_UART0->CTRL = 0;                             // also stops the baud rate generator
    CMSDK_UART0->BAUDDIV = 0xFFFF0;                    // slowest rate; the counter restarts from this value
    CMSDK_UART0->INTCLEAR = 0xFF;

    //enable tx and tx overrun in uart0
    CMSDK_UART0->CTRL = CMSDK_UART_CTRL_TXEN_Msk | CMSDK_UART_CTRL_TXORIRQEN_Msk;
    // Three writes, not two: the first goes straight to the shift register, the second fills the
    // holding register, the third finds it full - that is the overrun.
    CMSDK_UART0->DATA = 0x11;
    CMSDK_UART0->DATA = 0x22;
    CMSDK_UART0->DATA = 0x33;

    //wait for interrupt
    uint32_t timeout1 = 100000;
    while (((CMSDK_UART0->INTSTATUS & CMSDK_UART_INTSTATUS_TXORIRQ_Msk) == 0 ) && --timeout1){}
    if(!timeout1) not_set = 1;

    //Clear and re-check
    CMSDK_UART0->INTCLEAR = CMSDK_UART_INTSTATUS_TXORIRQ_Msk;
    if(CMSDK_UART0->INTSTATUS & CMSDK_UART_INTSTATUS_TXORIRQ_Msk) stuck = 1;

    // Send the two bytes that are still in the UART at divider 10 (two frames of 160 PCLK), then put
    // the console back before anything is printed. The rate is changed with the UART disabled.
    CMSDK_UART0->CTRL = 0;
    CMSDK_UART0->BAUDDIV = 10;
    CMSDK_UART0->CTRL = CMSDK_UART_CTRL_TXEN_Msk;
    console_drain();
    CMSDK_UART0->BAUDDIV = baud_console;
    CMSDK_UART0->CTRL = CMSDK_UART_CTRL_TXEN_Msk;
    if (not_set) { printf("Error: UART0 TX overrun IRQ did not signal\n"); errors++; }
    if (stuck)   { printf("Error: UART0 TX overrun stuck after clear\n"); errors++; }
    return errors;
 }

 //RX overrun: UART1 TX -> UART0 RX (loopback) at divider 10, UART0 never reads DATA
 static int test_uart_rx_overrun(void){
    int errors = 0;
    int not_set = 0, stuck = 0;
    printf("Test: UART RX overrun\n");
    uint32_t baud_console = CMSDK_UART0->BAUDDIV;
    console_drain();
    CMSDK_UART0->CTRL = 0;
    CMSDK_UART1->CTRL = 0;
    CMSDK_UART0->BAUDDIV = 10;
    CMSDK_UART1->BAUDDIV = 10;
    CMSDK_UART0->INTCLEAR = 0xFF;
    CMSDK_UART1->INTCLEAR = 0xFF;

    CMSDK_UART0->CTRL = CMSDK_UART_CTRL_RXEN_Msk | CMSDK_UART_CTRL_RXORIRQEN_Msk;
    CMSDK_UART1->CTRL = CMSDK_UART_CTRL_TXEN_Msk;

    //SEND BYTES FROM UART1 TO UART0
    for (int i = 0; i < 32; i++){
        while(CMSDK_UART1->STATE & CMSDK_UART_STATE_TXBF_Msk) {;}
        CMSDK_UART1->DATA = (0x30 + (i & 0xF));
    }
    // TXBF clear only means the last byte has left the holding register: two characters can still be
    // in flight, and each one that lands on the full RX buffer is a new overrun. Let the line go quiet
    // before the flag is checked and cleared, otherwise a late character re-sets it between the clear
    // and the re-check (timing dependent: passed from ROM in simulation, failed from flash on the board).
    while (CMSDK_UART1->STATE & CMSDK_UART_STATE_TXBF_Msk) {;}
    for (volatile int t = 0; t < 4000; t++) {;}

    if ((CMSDK_UART0->INTSTATUS & CMSDK_UART_INTSTATUS_RXORIRQ_Msk) == 0) not_set = 1;
    //Clear and verify
    CMSDK_UART0->INTCLEAR = CMSDK_UART_INTSTATUS_RXORIRQ_Msk;
    if (CMSDK_UART0->INTSTATUS & CMSDK_UART_INTSTATUS_RXORIRQ_Msk) stuck = 1;

    // Console back BEFORE anything is printed: UART0 TX is off here and UartPutc() spins on TXBF for
    // ever when the transmitter is disabled (the first error message hung the board).
    while (CMSDK_UART0->STATE & CMSDK_UART_STATE_RXBF_Msk) { volatile uint32_t d = CMSDK_UART0->DATA; (void)d; }
    CMSDK_UART0->INTCLEAR = 0xFF;
    CMSDK_UART0->BAUDDIV = baud_console;
    CMSDK_UART0->CTRL = CMSDK_UART_CTRL_TXEN_Msk;
    if (not_set) { printf("Error: UART0 RX overrun did not signal\n"); errors++; }
    if (stuck)   { printf("Error: UART0 RXOR IRQ stuck after clear\n"); errors++; }
    return errors;
 }

 /* The software reset part. A software reset restarts the CPU and the program starts again from main(), so the
    part is done in two passes, as in reset_controller_tests:
      pass 1 (no SWRESET cause at entry): every other part runs first. Then marks are written into UART0 and the
              reset is requested. Nothing of this pass runs after the request.
      pass 2 (SWRESET cause at entry): UART0 as it was at entry is checked, and the mark must be gone.
    Boot code that prints before it starts this image sets UART0 up again (UartStdOutInit() writes CTRL and
    BAUDDIV), so the reset values themselves are only seen when the image starts at the reset vector. */
 #define UART_MARK_BAUDDIV 0x123u

#ifndef SKIP_SWRESET_TEST
 static int test_uart_reset_request(void)
 {
    printf("Test: UART reset via SWRESET\n");
    printf("  Marks written, reset requested; the test goes on after the restart\n");
    console_drain();

    // 1) Marks in the UART registers
    CMSDK_UART0->CTRL = CMSDK_UART_CTRL_RXEN_Msk | CMSDK_UART_CTRL_TXEN_Msk;
    CMSDK_UART0->BAUDDIV = UART_MARK_BAUDDIV;
    CMSDK_UART0->INTCLEAR = 0xFF;

    // 2) Request the reset. The CPU restarts; the wait is bounded so that a system without a working reset
    //    controller fails here instead of hanging.
    MEGASOC_RESETCTRL->RESET_REQ = RESET_REQ_SWRESET_Msk;
    for (volatile uint32_t i = 0; i < 500000; i++) { }

    // 3) Still running: there was no reset. Console back, then report.
    UartStdOutInit();
    printf("  ERROR: execution continued after the SWRESET request\n");
    return 1;
 }
#endif

 static int test_uart_reset_after(uint32_t ctrl, uint32_t baud, uint32_t ist)
 {
    int errors = 0;
    printf("Test: UART reset via SWRESET, second pass after the restart\n");
    printf("  SWRESET cause latched\n");
    printf("  UART0 at entry: CTRL=0x%08x BAUDDIV=0x%08x INTSTATUS=0x%08x\n",
           (unsigned)ctrl, (unsigned)baud, (unsigned)ist);

    if (baud == UART_MARK_BAUDDIV) { printf("  ERROR: BAUDDIV still holds the mark written before the reset\n"); errors++; }
    if (ist  != 0x00000000)        { printf("  ERROR: INTSTATUS not reset\n"); errors++; }
    if (ctrl == 0x00000000 && baud == 0x00000000) {
        printf("  UART0 holds its reset values\n");
    } else if (baud != UART_MARK_BAUDDIV) {
        printf("  UART0 was set up again by the boot code before this image started; the mark is gone\n");
    }

    // Clear the cause, so that the next start is a full run again
    MEGASOC_RESETCTRL->RESET_STATUS = RESET_STATUS_SWRESET_Msk;
    int cleared = 0;
    for (volatile uint32_t i = 0; i < 500000; i++) {
        if ((MEGASOC_RESETCTRL->RESET_STATUS & RESET_STATUS_SWRESET_Msk) == 0) { cleared = 1; break; }
    }
    if (!cleared) { printf("  ERROR: SWRESET cause did not clear\n"); errors++; }

    return errors;
 }

 int main(void){
    int errors = 0;
    int second_pass = 0;
    // Before the console is set up: UART0 as the reset or the boot code left it, and the reset cause
    uint32_t entry_ctrl = CMSDK_UART0->CTRL;
    uint32_t entry_baud = CMSDK_UART0->BAUDDIV;
    uint32_t entry_ist  = CMSDK_UART0->INTSTATUS;
#ifndef SKIP_SWRESET_TEST
    second_pass = (MEGASOC_RESETCTRL->RESET_STATUS & RESET_STATUS_SWRESET_Msk) != 0;
#endif
    MEGASOC_RESETCTRL->RESET_STATUS = 0X10;
    UartStdOutInit();
    printf("MegaSoC CMSDK UART Integration test\n");

    if (second_pass) {
        // The other parts ran before the reset, without an issue
        errors += test_uart_reset_after(entry_ctrl, entry_baud, entry_ist);
    } else {
        errors += test_uart_addr_rw();
        //errors += test_uart_baud_ticks();
        errors += test_uart_loopback_both_directions();
        errors += test_uart_rx_overrun();
        errors += test_uart_tx_overrun();
#ifdef SKIP_SWRESET_TEST
        // For builds whose RTL has no megasoc_reset_ctrl (e.g. HAPS-SX FPGA builds up to 68, APB slot 11
        // unconnected): the request would do nothing and the part would fail. APP_TESTDEFINES=-DSKIP_SWRESET_TEST
        printf("Test: UART reset via SWRESET - skipped (no reset controller in FPGA build)\n");
#else
        // Last, and only after a clean run: the count of issues does not survive the reset
        if (errors == 0) errors += test_uart_reset_request();
        else printf("Test: UART reset via SWRESET - not run, %d issues before it\n", errors);
#endif
    }

    printf("Total integration issues in UART is %d\n", errors);

    if(errors != 0){
        TEST_FAIL();
    } else {
        TEST_PASS();
    }
 }
