/*
 * Trampolim windowed generico para o "PHY falso" do QEMU.
 *
 * O blob do libphy le `g_phyFuns` (uma tabela de ponteiros de funcao que
 * o `register_chipv7_phy` preenche) e chama as entradas por `callx8`.
 * No QEMU a calibracao da PHY nao termina (os registradores analogicos
 * nao existem), entao WIFIPHY=2 monta uma tabela em que toda entrada e'
 * este stub: e' um teste de FIACAO -- exercita o resto do caminho de
 * start/scan (MAC, ISR, filas, timers) sem radio.  NUNCA usar no silicio.
 *
 * Um stub chamado por `callx8` tem que girar a janela (entry) e voltar
 * com retw, como os trampolins de osi_stubs.S.
 */
	.section .text.wifi_wstub0, "ax"
	.align	4
	.globl	wifi_wstub0
	.type	wifi_wstub0, @function
wifi_wstub0:
	entry	a1, 16
	movi.n	a2, 0
	retw.n
	.size	wifi_wstub0, . - wifi_wstub0
