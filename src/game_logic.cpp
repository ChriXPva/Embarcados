#include "game_logic.h"
#include "display_ui.h"
#include "leaderboard.h"
#include "keyboard.h"
#include "audio.h"
#include "beatmap.h"
#include "driver/gpio.h"
#include "esp_sleep.h"

constexpr int PINS_PADS[5] = {38, 39, 40, 41, 45};
constexpr int PINS_LEDS[5] = {20, 15, 46, 16, 3};

static volatile unsigned long ultimoTempoInterrupcao[5] = {0, 0, 0, 0, 0};
static const unsigned long TEMPO_DEBOUNCE_MS = 150;
static const unsigned long TEMPO_INATIVIDADE_MS = 5000; // 5 segundos para modo ECONOMIA

void IRAM_ATTR ISR_Pad(void* arg) {
    int indicePad = (int)(intptr_t)arg;
    unsigned long agora = millis();

    if (agora - ultimoTempoInterrupcao[indicePad] > TEMPO_DEBOUNCE_MS) {
        ultimoTempoInterrupcao[indicePad] = agora;

        if (filaToques != NULL) {
            EventoToque evento = {indicePad, agora};
            BaseType_t xHigherPriorityTaskWoken = pdFALSE;
            xQueueSendFromISR(filaToques, &evento, &xHigherPriorityTaskWoken);
            if (xHigherPriorityTaskWoken) {
                portYIELD_FROM_ISR();
            }
        }
    }
}

void initGameHardware(void *pvParameters) {
    for (int i = 0; i < 4; i++) {
        pinMode(PINS_PADS[i], INPUT_PULLUP);
        pinMode(PINS_LEDS[i], OUTPUT);
        digitalWrite(PINS_LEDS[i], LOW);
        attachInterruptArg(digitalPinToInterrupt(PINS_PADS[i]), ISR_Pad, (void*)(intptr_t)i, FALLING);
    }

    xEventGroupSetBits(xInitEventGroup, BIT_INIT_GAME);
    vTaskDelete(NULL);
}

void executarModoEconomia() {
    // 1. Apagar todos os LEDs dos pads
    for (int i = 0; i < 5; i++) {
        pinMode(PINS_LEDS[i], OUTPUT);
        digitalWrite(PINS_LEDS[i], LOW);
    }

    // 2. Colocar DFPlayer Mini em modo sleep
    enviarComandoAudio(AUDIO_SLEEP, 0);
    vTaskDelay(pdMS_TO_TICKS(150));

    // 3. Desligar Display LCD (limpa, apaga backlight e desliga controlador)
    desligarDisplay();

    // 4. Desativar interrupções normais dos pads e configurar como wakeup do sleep
    for (int i = 0; i < 4; i++) {
        detachInterrupt(digitalPinToInterrupt(PINS_PADS[i]));
        pinMode(PINS_PADS[i], INPUT_PULLUP);
        gpio_wakeup_enable((gpio_num_t)PINS_PADS[i], GPIO_INTR_LOW_LEVEL);
    }

    // 5. Configurar matriz do teclado para despertar o ESP32
    prepararTecladoWakeup();

    // 6. Habilitar despertar por GPIO e entrar em Light Sleep
    esp_sleep_enable_gpio_wakeup();
    esp_light_sleep_start();

    // Ao acordar (qualquer pad ou tecla pressionada), reinicia o ESP32 para voltar ao INIT
    esp_restart();
}

void TaskJogoLogic(void *pvParameters) {
    EstadoJogo estadoAtual = INIT;
    unsigned long instanteAtivacaoPad = 0;
    const unsigned long TEMPO_LIMITE_MS = 1100;
    const unsigned long DURACAO_FEEDBACK_MS = 200;

    Jogador leaderboard[5];
    char ultimoNomeJogador[11] = "---";
    float ultimaPontuacao = 0.0;
    char nomeJogadorAtual[11] = "JOGADOR";

    EventoToque evento;
    char bufferL1[17];
    char bufferL2[17];
    char textoFeedbackAtual[17];

    unsigned long ultimaAtividadeMs = millis();

    for (;;) {
        switch (estadoAtual) {
            case INIT: {
                EventBits_t bits = xEventGroupWaitBits(xInitEventGroup, ALL_INIT_BITS, pdFALSE, pdTRUE, pdMS_TO_TICKS(5000));
                const EventBits_t bitsEsperados = ALL_INIT_BITS;
                
                if ((bits & bitsEsperados) == bitsEsperados) {
                    vTaskDelay(pdMS_TO_TICKS(3000));
                    carregarLeaderboard(leaderboard, ultimoNomeJogador, &ultimaPontuacao);
                    atualizarDisplay("SISTEMA PRONTO!", "INICIANDO JOGO");
                    vTaskDelay(pdMS_TO_TICKS(1500));
                    ultimaAtividadeMs = millis();
                    estadoAtual = MENU;
                } else {
                    atualizarDisplay("Falha na inicializacao!", "");
                    vTaskDelay(pdMS_TO_TICKS(1000));
                    if (!(bits & BIT_INIT_DISPLAY)) { atualizarDisplay("- Display LCD", ""); }
                    if (!(bits & BIT_INIT_KEYPAD))  { atualizarDisplay("- Teclado", ""); }
                    if (!(bits & BIT_INIT_GAME))    { atualizarDisplay("- HARDWARE JOGO", ""); }
                    if (!(bits & BIT_INIT_AUDIO))   { atualizarDisplay("- DFPlayer Mini", ""); }
                    vTaskDelay(pdMS_TO_TICKS(1000));
                }
                vTaskDelay(pdMS_TO_TICKS(500));
                break;
            }

            case MENU: {
                atualizarDisplay("1-Jogar", "2-Leaderboard");
                ultimaAtividadeMs = millis();

                if (filaToques != NULL) {
                    xQueueReset(filaToques);
                }

                while (estadoAtual == MENU) {
                    // Qualquer toque nos pads mantém o sistema acordado
                    if (filaToques != NULL && xQueueReceive(filaToques, &evento, 0) == pdTRUE) {
                        ultimaAtividadeMs = millis();
                    }

                    char tecla = lerTeclaNaoBloqueante();
                    if (tecla != '\0') {
                        ultimaAtividadeMs = millis();
                        if (tecla == '1') {
                            estadoAtual = REGISTRAR_NOME;
                        } else if (tecla == '2') {
                            estadoAtual = LEADERBOARD;
                        }
                    }

                    if (estadoAtual == MENU && (millis() - ultimaAtividadeMs) >= TEMPO_INATIVIDADE_MS) {
                        estadoAtual = ECONOMIA;
                    }

                    vTaskDelay(pdMS_TO_TICKS(50));
                }
                break;
            }
            
            case LEADERBOARD: {
                int posicaoExibicao = 0; 
                bool sairLeaderboard = false;
                ultimaAtividadeMs = millis();

                if (filaToques != NULL) {
                    xQueueReset(filaToques);
                }

                while (!sairLeaderboard) {
                    if (posicaoExibicao < 5) {
                        snprintf(bufferL1, sizeof(bufferL1), "%d-%s", posicaoExibicao + 1, leaderboard[posicaoExibicao].nome);
                        snprintf(bufferL2, sizeof(bufferL2), "Pts: %.0f", leaderboard[posicaoExibicao].pontuacao);
                    } else {
                        snprintf(bufferL1, sizeof(bufferL1), "6-%s (Ultimo)", ultimoNomeJogador);
                        snprintf(bufferL2, sizeof(bufferL2), "Pts: %.0f", ultimaPontuacao);
                    }

                    atualizarDisplay(bufferL1, bufferL2);

                    // Aguarda até 50ms por toque nos pads ou teclas
                    unsigned long inicioEspera = millis();
                    while ((millis() - inicioEspera) < 50 && !sairLeaderboard) {
                        if (filaToques != NULL && xQueueReceive(filaToques, &evento, 0) == pdTRUE) {
                            ultimaAtividadeMs = millis();
                        }

                        char tecla = lerTeclaNaoBloqueante();
                        if (tecla != '\0') {
                            ultimaAtividadeMs = millis();
                            if (tecla == '1') { 
                                posicaoExibicao = (posicaoExibicao + 1) % 6;
                                break; // Sai da espera curta para atualizar display imediatamente
                            } else if (tecla == '2') { 
                                sairLeaderboard = true;
                                estadoAtual = MENU;
                                break;
                            }
                        }

                        if (!sairLeaderboard && (millis() - ultimaAtividadeMs) >= TEMPO_INATIVIDADE_MS) {
                            sairLeaderboard = true;
                            estadoAtual = ECONOMIA;
                            break;
                        }

                        vTaskDelay(pdMS_TO_TICKS(20));
                    }
                }
                break;
            }

            case REGISTRAR_NOME: {
                atualizarDisplay("DIGITE SEU NOME:", "");
                bool nomeConfirmado = lerNomeTecladoMatricialComTimeout(TEMPO_INATIVIDADE_MS);
                
                if (nomeConfirmado) {
                    carregarNomeNVS(nomeJogadorAtual, sizeof(nomeJogadorAtual));
                    estadoAtual = JOGANDO;
                } else {
                    estadoAtual = ECONOMIA;
                }
                break;
            }

            case JOGANDO: {
                atualizarDisplay("O JOGO IRA", "COMECAR");
                vTaskDelay(pdMS_TO_TICKS(2500));
                enviarComandoAudio(AUDIO_PLAY, 2);

                if (filaToques != NULL) {
                    xQueueReset(filaToques);
                }

                float pontuacaoTotal = 0.0;
                float somaTemposResposta = 0.0;
                int totalAcertos = 0;
                int vidas = 100;
                uint32_t inicioJogo = millis();

                uint32_t fimFeedbackMs = 0;
                bool feedbackAtivo = false;
                memset(textoFeedbackAtual, 0, sizeof(textoFeedbackAtual));

                for (size_t rodada = 0; rodada < BEAT_COUNT; rodada++) {
                    uint32_t tempoAlvoMs = BEAT_MAP_MS[rodada];
        
                    while ((millis() - inicioJogo) < tempoAlvoMs) {
                        if (feedbackAtivo && (int32_t)(millis() - fimFeedbackMs) >= 0) {
                            feedbackAtivo = false;
                            snprintf(bufferL1, sizeof(bufferL1), "N:%d/%d Vidas:%d", (int)(rodada + 1), (int)BEAT_COUNT, vidas);
                            atualizarDisplay(bufferL1, "AGUARDE...");
                        }
                        vTaskDelay(pdMS_TO_TICKS(10));
                    }

                    int indicePadAtual = random(0, 4);
                    digitalWrite(PINS_LEDS[indicePadAtual], HIGH);
        
                    snprintf(bufferL1, sizeof(bufferL1), "N:%d/%d Vidas:%d", (int)(rodada + 1), (int)BEAT_COUNT, vidas);
                    
                    if (feedbackAtivo && (int32_t)(millis() - fimFeedbackMs) < 0) {
                        atualizarDisplay(bufferL1, textoFeedbackAtual);
                    } else {
                        feedbackAtivo = false;
                        atualizarDisplay(bufferL1, "PRESSIONE!");
                    }
        
                    instanteAtivacaoPad = millis();

                    uint32_t tempoJanelaMs = TEMPO_LIMITE_MS;
                    if (rodada + 1 < BEAT_COUNT) {
                        uint32_t deltaProximaNota = BEAT_MAP_MS[rodada + 1] - tempoAlvoMs;
                        if (deltaProximaNota < tempoJanelaMs) {
                            tempoJanelaMs = deltaProximaNota;
                        }
                    }

                    if (filaToques != NULL && xQueueReceive(filaToques, &evento, pdMS_TO_TICKS(tempoJanelaMs)) == pdTRUE) {
                        if (evento.indicePad == indicePadAtual) {
                            float tempoReacao = (float)(evento.instanteToque - instanteAtivacaoPad);
                            float pontoDaVez = 1000.0 - (0.5 * tempoReacao);
                            if (pontoDaVez < 0) pontoDaVez = 0;

                            pontuacaoTotal += pontoDaVez;
                            somaTemposResposta += tempoReacao;
                            totalAcertos++;
                
                            snprintf(textoFeedbackAtual, sizeof(textoFeedbackAtual), "+%.0f (%.0fms)", pontoDaVez, tempoReacao);
                            atualizarDisplay("ACERTOU! :)", textoFeedbackAtual);
                        } else {
                            vidas--;
                            snprintf(textoFeedbackAtual, sizeof(textoFeedbackAtual), "ERRADO! V:%d", vidas);
                            atualizarDisplay("ERROU! :(", textoFeedbackAtual);
                        }
                    } else {
                        vidas--;
                        snprintf(textoFeedbackAtual, sizeof(textoFeedbackAtual), "SEM TEMPO! V:%d", vidas);
                        atualizarDisplay("ERROU! :(", textoFeedbackAtual);
                    }

                    fimFeedbackMs = millis() + DURACAO_FEEDBACK_MS;
                    feedbackAtivo = true;

                    digitalWrite(PINS_LEDS[indicePadAtual], LOW);
        
                    if (filaToques != NULL) {
                        xQueueReset(filaToques);
                    }

                    if (vidas <= 0) {
                        enviarComandoAudio(AUDIO_STOP, 0);
                        vTaskDelay(pdMS_TO_TICKS(1000));
                        break;
                    }
                }

                atualizarRanking(leaderboard, nomeJogadorAtual, pontuacaoTotal, ultimoNomeJogador, &ultimaPontuacao);

                snprintf(bufferL2, sizeof(bufferL2), "Pontos: %.0f", pontuacaoTotal);
                if (vidas <= 0) {
                    atualizarDisplay("VOCE PERDEU! :(", bufferL2);
                } else {
                    atualizarDisplay("FIM DE JOGO! :)", bufferL2);
                }
                vTaskDelay(pdMS_TO_TICKS(3500));

                atualizarDisplay("Tentar de novo?", "1 - JGR | 2 - MENU");
                
                if (filaToques != NULL) {
                    xQueueReset(filaToques);
                }

                ultimaAtividadeMs = millis();
                bool decisaoTomada = false;

                while (!decisaoTomada) {
                    if (filaToques != NULL && xQueueReceive(filaToques, &evento, pdMS_TO_TICKS(20)) == pdTRUE) {
                        ultimaAtividadeMs = millis();
                        if (evento.indicePad == 0) { 
                            estadoAtual = JOGANDO;
                            decisaoTomada = true;
                        } else if (evento.indicePad == 1) { 
                            estadoAtual = MENU;
                            decisaoTomada = true;
                        }
                    }

                    // Também considera teclas do teclado matricial para manter ativo
                    if (!decisaoTomada && lerTeclaNaoBloqueante() != '\0') {
                        ultimaAtividadeMs = millis();
                    }

                    if (!decisaoTomada && (millis() - ultimaAtividadeMs) >= TEMPO_INATIVIDADE_MS) {
                        estadoAtual = ECONOMIA;
                        decisaoTomada = true;
                    }
                }
                break;
            }

            case ECONOMIA: {
                atualizarDisplay("MODO ECONOMIA", "Desligando...");
                vTaskDelay(pdMS_TO_TICKS(800));
                executarModoEconomia();
                break;
            }
        }
    }
}