#include "game_logic.h"
#include "display_ui.h"
#include "leaderboard.h"
#include "keyboard.h"
#include "audio.h"
#include "beatmap.h"
#include "driver/gpio.h"
#include "esp_sleep.h"

constexpr int PINS_PADS[5] = {40, 39, 38, 41, 45};
constexpr int PINS_LEDS[5] = {20, 15, 46, 16, 3};

static volatile unsigned long ultimoTempoInterrupcao[5] = {0, 0, 0, 0, 0};
static const unsigned long TEMPO_DEBOUNCE_MS = 300;
static const int TEMPO_INATIVIDADE_MS = 5000;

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

void configurarHardwarePadsNormal() {
    for (int i = 0; i < 5; i++) {
        gpio_num_t pino = (gpio_num_t)PINS_PADS[i];
        gpio_wakeup_disable(pino); // Garante que o wakeup esteja desligado
        gpio_reset_pin(pino);
        
        pinMode(PINS_PADS[i], INPUT_PULLUP);
        pinMode(PINS_LEDS[i], OUTPUT);
        digitalWrite(PINS_LEDS[i], LOW);
        
        ultimoTempoInterrupcao[i] = 0;
        attachInterruptArg(digitalPinToInterrupt(PINS_PADS[i]), ISR_Pad, (void*)(intptr_t)i, FALLING);
    }
}

void initGameHardware(void *pvParameters) {
    configurarHardwarePadsNormal();

    // DEBUG: teste de LEDs no boot - acende um por vez, na ordem do índice 0 a 4.
    // Se algum não acender, o problema é naquele pino/LED (veja o GPIO no Serial).
    for (int i = 0; i < 5; i++) {
        Serial.printf("[TESTE LED] indice=%d GPIO %d\n", i, PINS_LEDS[i]);
        digitalWrite(PINS_LEDS[i], HIGH);
        vTaskDelay(pdMS_TO_TICKS(400));
        digitalWrite(PINS_LEDS[i], LOW);
    }

    xEventGroupSetBits(xInitEventGroup, BIT_INIT_GAME);
    vTaskDelete(NULL);
}

void TaskJogoLogic(void *pvParameters) {
    EstadoJogo estadoAtual = INIT;
    unsigned long instanteAtivacaoPad = 0;
    const unsigned long TEMPO_LIMITE_MS = 1100;
    const unsigned long DURACAO_FEEDBACK_MS = 500;

    Jogador leaderboard[5];
    char ultimoNomeJogador[11] = "---";
    float ultimaPontuacao = 0.0;

    EventoToque evento;
    char bufferL1[17];
    char bufferL2[17];
    char textoFeedbackAtual[17];

    unsigned long ultimaAtividadeMs = millis();

    // Resultado da última partida (preenchido em JOGANDO, usado em ENCERRAMENTO)
    float pontuacaoTotal = 0.0;
    int vidas = 0;

    for (;;) {
        switch (estadoAtual) {
            case INIT: {
                // Timeout folgado: só a animação do display leva ~4 s e o DFPlayer (com reset)
                // pode levar ~4-5 s. Com 5 s o jogo acusava falha antes de tudo terminar.
                EventBits_t bits = xEventGroupWaitBits(xInitEventGroup, ALL_INIT_BITS, pdFALSE, pdTRUE, pdMS_TO_TICKS(12000));
                const EventBits_t bitsEsperados = ALL_INIT_BITS;
                Serial.printf("[INIT] t=%lu ms  bits=0x%02X  (DISPLAY=%d TECLADO=%d HW=%d AUDIO=%d)\n",
                              millis(), (unsigned)bits,
                              !!(bits & BIT_INIT_DISPLAY), !!(bits & BIT_INIT_KEYPAD),
                              !!(bits & BIT_INIT_GAME), !!(bits & BIT_INIT_AUDIO));

                if ((bits & bitsEsperados) == bitsEsperados) {
                    vTaskDelay(pdMS_TO_TICKS(3000));
                    carregarLeaderboard(leaderboard, ultimoNomeJogador, &ultimaPontuacao);
                    atualizarDisplay("SISTEMA PRONTO!", "INICIANDO JOGO");
                    vTaskDelay(pdMS_TO_TICKS(1500));
                    ultimaAtividadeMs = millis();
                    estadoAtual = MENU;
                } else {
                    // Monta a lista de módulos que faltaram numa única tela (máx. 16 colunas)
                    char faltando[17] = "";
                    if (!(bits & BIT_INIT_DISPLAY)) strncat(faltando, "LCD ", sizeof(faltando) - strlen(faltando) - 1);
                    if (!(bits & BIT_INIT_KEYPAD))  strncat(faltando, "TEC ", sizeof(faltando) - strlen(faltando) - 1);
                    if (!(bits & BIT_INIT_GAME))    strncat(faltando, "HW ",  sizeof(faltando) - strlen(faltando) - 1);
                    if (!(bits & BIT_INIT_AUDIO))   strncat(faltando, "AUDIO", sizeof(faltando) - strlen(faltando) - 1);
                    atualizarDisplay("FALHA NA INICIO:", faltando);
                    vTaskDelay(pdMS_TO_TICKS(2000));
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

                int posicaoDesenhada = -1; // força o primeiro desenho

                while (!sairLeaderboard) {
                    // Só redesenha quando a posição muda. Redesenhar a cada 50 ms (clear + print)
                    // deixava a 2ª linha apagada na maior parte do tempo -> parecia "fraca".
                    if (posicaoExibicao != posicaoDesenhada) {
                    posicaoDesenhada = posicaoExibicao;
                    if (posicaoExibicao < 5) {
                        snprintf(bufferL1, sizeof(bufferL1), "%d-%s", posicaoExibicao + 1, leaderboard[posicaoExibicao].nome);
                        snprintf(bufferL2, sizeof(bufferL2), "Pts: %.0f", leaderboard[posicaoExibicao].pontuacao);
                    } else {
                        snprintf(bufferL1, sizeof(bufferL1), "6-%s (Ultimo)", ultimoNomeJogador);
                        snprintf(bufferL2, sizeof(bufferL2), "Pts: %.0f", ultimaPontuacao);
                    }

                    atualizarDisplay(bufferL1, bufferL2);
                    }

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
                        vTaskDelay(pdMS_TO_TICKS(20));
                    }
                }
                break;
            }

            case REGISTRAR_NOME: {
                bool nomeConfirmado = lerNomeTecladoMatricialComTimeout(TEMPO_INATIVIDADE_MS);
                
                if (nomeConfirmado) {
                    estadoAtual = JOGANDO;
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

                pontuacaoTotal = 0.0;
                float somaTemposResposta = 0.0;
                int totalAcertos = 0;
                vidas = 3;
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

                    int indicePadAtual = random(0, 5);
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
                        // DEBUG: compara LED aceso com o pad recebido (dt negativo = toque anterior ao LED)
                        Serial.printf("[DEBUG] LED=%d (GPIO %d)  pad=%d (GPIO %d)  dt=%ld ms\n",
                                      indicePadAtual, PINS_LEDS[indicePadAtual],
                                      evento.indicePad, PINS_PADS[evento.indicePad],
                                      (long)(evento.instanteToque - instanteAtivacaoPad));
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
                        // DEBUG: ninguém apertou a tempo - mostra qual LED deveria estar aceso
                        Serial.printf("[DEBUG] SEM TEMPO  LED=%d (GPIO %d)  nivel lido=%d\n",
                                      indicePadAtual, PINS_LEDS[indicePadAtual],
                                      digitalRead(PINS_LEDS[indicePadAtual]));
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

                    // Vidas zeradas em qualquer momento da música -> encerra a partida
                    if (vidas <= 0) {
                        break;
                    }
                }

                // Fim da partida (música acabou ou vidas zeraram)
                estadoAtual = ENCERRAMENTO;
                break;
            }

            case ENCERRAMENTO: {
                enviarComandoAudio(AUDIO_PAUSE, 0);
                for (int i = 0; i < 5; i++) {
                    digitalWrite(PINS_LEDS[i], LOW); // Garante todos os LEDs apagados
                }

                atualizarRanking(leaderboard, nomeJogadorAtual, pontuacaoTotal, ultimoNomeJogador, &ultimaPontuacao);

                snprintf(bufferL2, sizeof(bufferL2), "Pontos: %.0f", pontuacaoTotal);
                if (vidas <= 0) {
                    atualizarDisplay("VOCE PERDEU! :(", bufferL2);
                } else {
                    atualizarDisplay("FIM DE JOGO! :)", bufferL2);
                }
                vTaskDelay(pdMS_TO_TICKS(3500));

                atualizarDisplay("Tentar de novo?", "1-JOGAR  2-MENU");
                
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

                    // Teclado matricial: 1 = jogar de novo, 2 = voltar ao menu
                    if (!decisaoTomada) {
                        char tecla = lerTeclaNaoBloqueante();
                        if (tecla != '\0') {
                            ultimaAtividadeMs = millis();
                            if (tecla == '1') {
                                estadoAtual = JOGANDO;
                                decisaoTomada = true;
                            } else if (tecla == '2') {
                                estadoAtual = MENU;
                                decisaoTomada = true;
                            }
                        }
                    }
                }
                break;
            }
        }
    }
}