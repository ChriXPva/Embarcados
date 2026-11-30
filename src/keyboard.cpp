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
char lerTeclaNaoBloqueante() {
    char tecla = keypad.getKey();
    if (tecla != NO_KEY && tecla != '\0') {
        if (tecla != '*' && tecla != '#') {
            enviarComandoAudio(AUDIO_PLAY, 5);
        }
        return tecla;
    }
    return '\0';
}

void initKeypad(void *pvParameters) {
    keypad.setDebounceTime(20);

    // Carrega o nome armazenado no NVS
    carregarNomeNVS(nomeJogadorAtual, sizeof(nomeJogadorAtual));
    xEventGroupSetBits(xInitEventGroup, BIT_INIT_KEYPAD);
    
    vTaskDelete(NULL);
}

void prepararTecladoWakeup() {
    // Coloca todas as linhas em nível lógico LOW
    for (byte r = 0; r < LINHAS; r++) {
        gpio_num_t pinoLinha = (gpio_num_t)pinosLinhas[r];
        gpio_reset_pin(pinoLinha);
        gpio_set_direction(pinoLinha, GPIO_MODE_OUTPUT);
        gpio_set_level(pinoLinha, 0);
    }

    // Configura todas as colunas com pull-up ativo e wakeup por nível LOW
    for (byte c = 0; c < COLUNAS; c++) {
        gpio_num_t pinoColuna = (gpio_num_t)pinosColunas[c];
        gpio_reset_pin(pinoColuna);
        gpio_set_direction(pinoColuna, GPIO_MODE_INPUT);
        gpio_pulldown_dis(pinoColuna);
        gpio_pullup_en(pinoColuna);
        gpio_wakeup_enable(pinoColuna, GPIO_INTR_LOW_LEVEL);
    }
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