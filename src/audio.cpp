#include "audio.h"

HardwareSerial SerialDFPlayer(1);
DFRobotDFPlayerMini myDFPlayer;

void initAudio(void *pvParameters) {
    vTaskDelay(pdMS_TO_TICKS(1500));

    SerialDFPlayer.begin(9600, SERIAL_8N1, ESP32_RX_PIN, ESP32_TX_PIN);

    vTaskDelay(pdMS_TO_TICKS(500));
    
    // doReset = true: após acordar do modo economia o DFPlayer ainda está em sleep,
    // e só o comando de reset o tira desse estado.
    if (!myDFPlayer.begin(SerialDFPlayer, true, true)) {
        Serial.println("ERRO NO AUDIO!");
    }
    myDFPlayer.setTimeOut(500);
    myDFPlayer.volume(20);

    myDFPlayer.playMp3Folder(1); 
    xEventGroupSetBits(xInitEventGroup, BIT_INIT_AUDIO);
    vTaskDelete(NULL); // Libera memória
}

void taskAudio(void *pvParameters) {
    ComandoAudio cmd;

    for (;;) {
        if (xQueueReceive(filaAudio, &cmd, portMAX_DELAY) == pdTRUE) {
            switch (cmd.acao) {
                case AUDIO_PLAY:
                    myDFPlayer.play(cmd.faixa);
                    break;
                case AUDIO_PAUSE:
                    myDFPlayer.pause();
                    break;
                case AUDIO_START:
                    myDFPlayer.start();
                    break;
                case AUDIO_STOP:
                    myDFPlayer.stop();
                    break;
                case AUDIO_SLEEP:
                    myDFPlayer.stop();
                    vTaskDelay(pdMS_TO_TICKS(50));
                    myDFPlayer.sleep();
                    break;
                case AUDIO_WAKE:
                    myDFPlayer.reset(); // Acorda o DFPlayer Mini do modo sleep de forma confiável
                    vTaskDelay(pdMS_TO_TICKS(500));
                    myDFPlayer.volume(5);
                    myDFPlayer.playMp3Folder(1); // Toca o som de inicialização igual ao boot
                    break;
            }
        }
    }
}

void enviarComandoAudio(AcaoAudio acao, int faixa) {
    if (filaAudio != NULL) {
        ComandoAudio cmd = {acao, faixa};
        xQueueSend(filaAudio, &cmd, pdMS_TO_TICKS(50));
    }
}

void acordarAudio() {
    enviarComandoAudio(AUDIO_WAKE, 0);
}