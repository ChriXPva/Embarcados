#include "keyboard.h"
#include "display_ui.h"
#include "leaderboard.h"
#include "audio.h"
#include "driver/gpio.h"
#include "esp_sleep.h"

// Buffer global do nome do jogador atual
char nomeJogadorAtual[11] = "JOGADOR";

const byte LINHAS = 4;
const byte COLUNAS = 3;

char teclas[LINHAS][COLUNAS] = {
    {'1', '2', '3'},
    {'4', '5', '6'},
    {'7', '8', '9'},
    {'*', '0', '#'}
};

byte pinosLinhas[LINHAS]   = {1, 2, 36, 35};
byte pinosColunas[COLUNAS] = {47, 21, 14};

static Keypad keypad = Keypad(makeKeymap(teclas), pinosLinhas, pinosColunas, LINHAS, COLUNAS);

struct MapTecla {
    char tecla;
    const char* caracteres;
};

const MapTecla mapaMultitap[] = {
    {'1', "ABC1"},
    {'2', "DEF2"},
    {'3', "GHI3"},
    {'4', "JKL4"},
    {'5', "MNO5"},
    {'6', "PQR6"},
    {'7', "STU7"},
    {'8', "VWX8"},
    {'9', "YZ9"},
    {'0', " 0"}
};

const char* getCaracteresDaTecla(char tecla) {
    for (int i = 0; i < 10; i++) {
        if (mapaMultitap[i].tecla == tecla) {
            return mapaMultitap[i].caracteres;
        }
    }
    return NULL;
}

// Leitura não-bloqueante para permitir contagem de timeout de inatividade
static const unsigned int TEMPO_SEGURAR_RESET_MS = 2000;

// Segurar '*' por 2 s reinicia o display LCD (vale em qualquer tela que leia o teclado)
static void verificarResetDisplay() {
    static bool resetDisparado = false;
    bool segurandoAsterisco = false;

    for (int i = 0; i < LIST_MAX; i++) {
        if (keypad.key[i].kchar == '*' && keypad.key[i].kstate == HOLD) {
            segurandoAsterisco = true;
        }
    }

    if (segurandoAsterisco && !resetDisparado) {
        resetDisparado = true; // dispara só uma vez por "segurada"
        Serial.println("[LCD] Reset do display pedido pelo teclado");
        reiniciarDisplay();
    } else if (!segurandoAsterisco) {
        resetDisparado = false;
    }
}

char lerTeclaNaoBloqueante() {
    char tecla = keypad.getKey();
    verificarResetDisplay();
    if (tecla != NO_KEY && tecla != '\0') {
        if (tecla != '*' && tecla != '#') {
            enviarComandoAudio(AUDIO_PLAY, 5);
        }
        return tecla;
    }
    return '\0';
}

void initKeypad(void *pvParameters) {
    // Garante que nenhum hold de um modo economia anterior ficou ativo nas linhas
    for (byte r = 0; r < LINHAS; r++) {
        gpio_hold_dis((gpio_num_t)pinosLinhas[r]);
    }
    keypad.setDebounceTime(20);
    keypad.setHoldTime(TEMPO_SEGURAR_RESET_MS);

    // Carrega o nome armazenado no NVS
    carregarNomeNVS(nomeJogadorAtual, sizeof(nomeJogadorAtual));
    xEventGroupSetBits(xInitEventGroup, BIT_INIT_KEYPAD);
    
    vTaskDelete(NULL);
}

void prepararTecladoWakeup() {
    // 1. Coloca todas as linhas em LOW e TRAVA o estado durante o Light Sleep
    for (byte r = 0; r < LINHAS; r++) {
        gpio_num_t pinoLinha = (gpio_num_t)pinosLinhas[r];
        gpio_hold_dis(pinoLinha);
        gpio_reset_pin(pinoLinha);
        gpio_set_direction(pinoLinha, GPIO_MODE_OUTPUT);
        gpio_set_level(pinoLinha, 0);
        gpio_hold_en(pinoLinha); // ESSENCIAL no ESP32-S3 para manter LOW no sleep!
    }

    // 2. Configura todas as colunas com pull-up ativo e wakeup por nível LOW
    for (byte c = 0; c < COLUNAS; c++) {
        gpio_num_t pinoColuna = (gpio_num_t)pinosColunas[c];
        gpio_hold_dis(pinoColuna);
        gpio_reset_pin(pinoColuna);
        gpio_set_direction(pinoColuna, GPIO_MODE_INPUT);
        gpio_pulldown_dis(pinoColuna);
        gpio_pullup_en(pinoColuna);
        gpio_wakeup_enable(pinoColuna, GPIO_INTR_LOW_LEVEL);
    }
}

// Só é válido depois de prepararTecladoWakeup() (linhas em LOW, colunas com pull-up):
// qualquer tecla apertada puxa sua coluna para LOW.
bool tecladoAlgumaTeclaPressionada() {
    for (byte c = 0; c < COLUNAS; c++) {
        if (gpio_get_level((gpio_num_t)pinosColunas[c]) == 0) return true;
    }
    return false;
}

void restaurarTecladoNormal() {
    // 1. Desativa wakeup e solta o hold das linhas
    for (byte c = 0; c < COLUNAS; c++) {
        gpio_num_t pinoColuna = (gpio_num_t)pinosColunas[c];
        gpio_wakeup_disable(pinoColuna);
        gpio_reset_pin(pinoColuna);
        pinMode(pinosColunas[c], INPUT_PULLUP);
    }

    for (byte r = 0; r < LINHAS; r++) {
        gpio_num_t pinoLinha = (gpio_num_t)pinosLinhas[r];
        gpio_hold_dis(pinoLinha); // Libera a trava do pino
        gpio_reset_pin(pinoLinha);
        pinMode(pinosLinhas[r], INPUT_PULLUP);
    }

    // 2. Reinicializa a instância do Keypad para reconhecer os pinos novamente
    keypad = Keypad(makeKeymap(teclas), pinosLinhas, pinosColunas, LINHAS, COLUNAS);
    keypad.setDebounceTime(20);
    keypad.setHoldTime(TEMPO_SEGURAR_RESET_MS);
}

bool lerNomeTecladoMatricialComTimeout(unsigned long timeoutInatividadeMs) {
    char nomeTemp[11] = "";
    int posCursor = 0;
    
    char ultimaTecla = '\0';
    int subIndice = 0;
    unsigned long ultimoTempoPressionado = 0;
    bool aguardandoTimeout = false;

    unsigned long ultimaAtividadeMs = millis();
    char bufferLinha2[17] = "";

    // Exibe tela inicial de digitação com o cursor indicativo '_'
    snprintf(bufferLinha2, sizeof(bufferLinha2), "%s_", nomeTemp);
    atualizarDisplay("DIGITE SEU NOME:", bufferLinha2);

    while (true) {
        char tecla = lerTeclaNaoBloqueante();
        unsigned long agora = millis();

        // Verifica se houve toque nos pads físicos também (reseta inatividade se houver)
        if (filaToques != NULL && uxQueueMessagesWaiting(filaToques) > 0) {
            EventoToque evDummy;
            xQueueReceive(filaToques, &evDummy, 0);
            ultimaAtividadeMs = agora;
        }

        // Verifica timeout de inatividade (5 segundos sem apertar nada)
        if (tecla == '\0' && (agora - ultimaAtividadeMs) >= timeoutInatividadeMs) {
            return false; // Sinaliza para entrar em ECONOMIA
        }

        // 1. TIMEOUT DO MULTI-TAP (800ms sem pressionar a mesma tecla)
        if (aguardandoTimeout && (agora - ultimoTempoPressionado > 800)) {
            posCursor++;
            if (posCursor > 10) posCursor = 10;
            
            aguardandoTimeout = false;
            ultimaTecla = '\0';
            
            if (posCursor < 10) {
                snprintf(bufferLinha2, sizeof(bufferLinha2), "%s_", nomeTemp);
            } else {
                snprintf(bufferLinha2, sizeof(bufferLinha2), "%s", nomeTemp);
            }
            atualizarDisplay("DIGITE SEU NOME:", bufferLinha2);
        }

        // 2. PROCESSAMENTO DAS TECLAS
        if (tecla != '\0') {
            ultimaAtividadeMs = agora;
            
            if (tecla == '#') { // CONFIRMAR E GRAVAR NOME
                enviarComandoAudio(AUDIO_PLAY, 6);
                if (strlen(nomeTemp) == 0) {
                    strcpy(nomeJogadorAtual, "JOGADOR");
                } else {
                    strncpy(nomeJogadorAtual, nomeTemp, sizeof(nomeJogadorAtual) - 1);
                    nomeJogadorAtual[sizeof(nomeJogadorAtual) - 1] = '\0';
                }

                salvarNomeNVS(nomeJogadorAtual);
                break; // Encerra a leitura
            }
            else if (tecla == '*') { // BACKSPACE (APAGAR)
                enviarComandoAudio(AUDIO_PLAY, 7);
                if (aguardandoTimeout) {
                    aguardandoTimeout = false;
                    nomeTemp[posCursor] = '\0';
                } else if (posCursor > 0) {
                    posCursor--;
                    nomeTemp[posCursor] = '\0';
                }
                ultimaTecla = '\0';

                snprintf(bufferLinha2, sizeof(bufferLinha2), "%s_", nomeTemp);
                atualizarDisplay("DIGITE SEU NOME:", bufferLinha2);
            }
            else { // TECLAS NUMÉRICAS (0 a 9)
                const char* opcoes = getCaracteresDaTecla(tecla);
                if (opcoes != NULL) {
                    int numOpcoes = strlen(opcoes);

                    if (tecla == ultimaTecla && aguardandoTimeout) {
                        subIndice = (subIndice + 1) % numOpcoes;
                    } else {
                        if (aguardandoTimeout) {
                            posCursor++;
                        }
                        if (posCursor >= 10) {
                            posCursor = 10;
                            aguardandoTimeout = false;
                            ultimaTecla = '\0';
                            continue;
                        }
                        subIndice = 0;
                    }

                    char letraAtual = opcoes[subIndice];
                    nomeTemp[posCursor] = letraAtual;
                    nomeTemp[posCursor + 1] = '\0';

                    ultimaTecla = tecla;
                    ultimoTempoPressionado = agora;
                    aguardandoTimeout = true;

                    snprintf(bufferLinha2, sizeof(bufferLinha2), "%s", nomeTemp);
                    atualizarDisplay("DIGITE SEU NOME:", bufferLinha2);
                }
            }
        }

        vTaskDelay(pdMS_TO_TICKS(20));
    }

    atualizarDisplay("NOME GRAVADO:", nomeJogadorAtual);
    vTaskDelay(pdMS_TO_TICKS(1500));
    return true;
}