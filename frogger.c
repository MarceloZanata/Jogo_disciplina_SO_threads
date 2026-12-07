#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <pthread.h>
#include <semaphore.h>
#include <SDL2/SDL.h>

/* ================= CONFIGURAÇÕES DO JOGO ================= */
#define LARGURA_GRADE   16
#define ALTURA_GRADE    10
#define TAM_BLOCO       48   // Cada célula tem 48x48 pixels

#define JANELA_LARGURA  (LARGURA_GRADE * TAM_BLOCO)
#define JANELA_ALTURA   (ALTURA_GRADE * TAM_BLOCO)

// Layout vertical (em linhas da grade)
#define LINHA_HUD            0
#define LINHA_CHEGADA        1
#define LINHA_PRIMEIRA_PISTA 2
#define NUM_PISTAS           6
#define LINHA_INICIO         (LINHA_PRIMEIRA_PISTA + NUM_PISTAS) // 8 e 9

#define MAX_CARROS_PISTA     3
#define CARRO_CELULAS        2
#define CARRO_LARGURA_PX     (CARRO_CELULAS * TAM_BLOCO - 6)

#define MAX_TURBO            3
#define PONTOS_TRAVESSIA     100
#define PONTOS_META          300

/* ================= ESTADO COMPARTILHADO ================= */
// Tudo abaixo só pode ser lido/escrito com sem_estado travado.
static int jogador_x = LARGURA_GRADE / 2;
static int jogador_y = ALTURA_GRADE - 1;

static int jogo_ativo = 1;
static int vitoria    = 0;
static int pontuacao  = 0;

// 1 = parte de um carro, 0 = pista livre (cada carro ocupa 2 células)
static int mapa_carros[NUM_PISTAS][LARGURA_GRADE];

/* ================= SEMÁFOROS ================= */
// Semáforo binário (inicia em 1): protege o estado compartilhado e mapa_carros.
// Cada thread deve executar sem_wait antes de acessar esses dados e sem_post ao terminar.
static sem_t sem_estado;
// Semáforo contador: cada unidade representa uma carga de turbo disponível.
// A thread de recarga adiciona cargas; o jogador consome uma com sem_trywait.
static sem_t sem_turbo;

/* ================= PISTAS ================= */
typedef struct {
    int id_pista;
    int direcao;       // 1 = direita, -1 = esquerda
    int velocidade_us; // Tempo entre movimentos
} ConfigPista;

static int direcao_da_pista(int pista) {
    return (pista % 2 == 0) ? 1 : -1;
}

/* ================= REGRAS (chamar com sem_estado travado) ================= */
static void verificar_colisao(void) {
    int pista = jogador_y - LINHA_PRIMEIRA_PISTA;
    if (pista >= 0 && pista < NUM_PISTAS && mapa_carros[pista][jogador_x]) {
        jogo_ativo = 0;
        vitoria = 0;
    }
}

static void reiniciar_posicao_jogador(void) {
    jogador_x = LARGURA_GRADE / 2;
    jogador_y = ALTURA_GRADE - 1;
}

/* ================= THREADS DE PISTA: MOVIMENTO DOS CARROS ================= */
// Uma thread independente por pista. Ela inicializa os carros da pista e,
// em cada ciclo, aguarda seu intervalo e atualiza o mapa protegido por sem_estado.
static void* thread_pista(void* arg) {
    ConfigPista* cfg = (ConfigPista*)arg;
    int pista = cfg->id_pista;

    // A inicialização dos carros também altera o mapa compartilhado.
    sem_wait(&sem_estado);
    int espacamento = LARGURA_GRADE / MAX_CARROS_PISTA;
    for (int i = 0; i < MAX_CARROS_PISTA; i++) {
        int pos = (i * espacamento + pista * 2) % LARGURA_GRADE;
        for (int c = 0; c < CARRO_CELULAS; c++)
            mapa_carros[pista][(pos + c) % LARGURA_GRADE] = 1;
    }
    sem_post(&sem_estado);

    while (1) {
        usleep(cfg->velocidade_us);

        // Mantém a atualização dos carros e a verificação de colisão atômicas
        // em relação à movimentação do jogador e à renderização.
        sem_wait(&sem_estado);
        if (!jogo_ativo) {
            sem_post(&sem_estado);
            break;
        }

        int* faixa = mapa_carros[pista];
        if (cfg->direcao == 1) {
            int ultimo = faixa[LARGURA_GRADE - 1];
            memmove(&faixa[1], &faixa[0], (LARGURA_GRADE - 1) * sizeof(int));
            faixa[0] = ultimo;
        } else {
            int primeiro = faixa[0];
            memmove(&faixa[0], &faixa[1], (LARGURA_GRADE - 1) * sizeof(int));
            faixa[LARGURA_GRADE - 1] = primeiro;
        }

        verificar_colisao();
        sem_post(&sem_estado);
    }
    return NULL;
}

/* ================= THREAD DE RECARGA DE TURBO ================= */
// Thread periódica que verifica se o jogo continua ativo e repõe até MAX_TURBO cargas.
static void* thread_recarga_turbo(void* arg) {
    (void)arg;
    while (1) {
        // +1 turbo a cada 4 s, dormindo em fatias para encerrar rápido
        int ativo = 1;
        for (int i = 0; i < 40 && ativo; i++) {
            usleep(100000);
            sem_wait(&sem_estado);
            ativo = jogo_ativo;
            sem_post(&sem_estado);
        }
        if (!ativo) break;

        int valor;
        sem_getvalue(&sem_turbo, &valor);
        if (valor < MAX_TURBO) sem_post(&sem_turbo);
    }
    return NULL;
}

/* ================= ENTRADA DO JOGADOR ================= */
static void mover_jogador(SDL_Keycode tecla) {
    sem_wait(&sem_estado);
    if (!jogo_ativo) {
        sem_post(&sem_estado);
        return;
    }

    switch (tecla) {
        case SDLK_SPACE:
        case SDLK_UP:
        case SDLK_w: {
            // Turbo salta a primeira pista e verifica apenas a posição de aterrissagem.
            int passos = 1;
            if (tecla == SDLK_SPACE && jogador_y > LINHA_CHEGADA &&
                sem_trywait(&sem_turbo) == 0) {
                passos = 2;
            }
            if (jogador_y > LINHA_CHEGADA) {
                jogador_y -= passos;
                if (jogador_y < LINHA_CHEGADA) jogador_y = LINHA_CHEGADA;
                verificar_colisao();
            }
            break;
        }
        case SDLK_DOWN:
        case SDLK_s:
            if (jogador_y + 1 < ALTURA_GRADE) { jogador_y++; verificar_colisao(); }
            break;
        case SDLK_LEFT:
        case SDLK_a:
            if (jogador_x > 0) { jogador_x--; verificar_colisao(); }
            break;
        case SDLK_RIGHT:
        case SDLK_d:
            if (jogador_x + 1 < LARGURA_GRADE) { jogador_x++; verificar_colisao(); }
            break;
        case SDLK_ESCAPE:
        case SDLK_q:
            jogo_ativo = 0;
            break;
    }

    if (jogo_ativo && jogador_y == LINHA_CHEGADA) {
        pontuacao += PONTOS_TRAVESSIA;
        reiniciar_posicao_jogador();
        if (pontuacao >= PONTOS_META) {
            jogo_ativo = 0;
            vitoria = 1;
        }
    }

    sem_post(&sem_estado);
}

/* ================= PRIMITIVAS DE DESENHO ================= */
typedef struct { Uint8 r, g, b; } Cor;

static const Cor COR_ASFALTO   = { 35,  38,  45};
static const Cor COR_HUD       = { 18,  20,  24};
static const Cor COR_GRAMA     = { 39, 174,  96};
static const Cor COR_CALCADA   = { 95, 105, 115};
static const Cor COR_TRACO     = { 90,  95, 105};
static const Cor COR_VAZIO     = { 60,  65,  75};
static const Cor COR_TURBO     = { 52, 152, 219};
static const Cor COR_BRANCO    = {255, 255, 255};
static const Cor COR_PRETO     = { 20,  20,  24};
static const Cor COR_CINZA     = {150, 155, 165};
static const Cor COR_VIDRO     = {170, 220, 245};
static const Cor COR_FAROL     = {255, 235, 120};
static const Cor COR_LANTERNA  = {200,  30,  30};
static const Cor COR_SAPO      = { 46, 204, 113};
static const Cor COR_SAPO_ESC  = { 30, 140,  80};
static const Cor COR_BARRIGA   = {170, 255, 190};
static const Cor COR_SAPO_MORTO= {190,  70,  60};
static const Cor COR_VITORIA   = { 46, 255, 113};
static const Cor COR_DERROTA   = {231,  76,  60};

static const Cor CORES_CARROS[NUM_PISTAS] = {
    {231,  76,  60}, {243, 156,  18}, { 52, 152, 219},
    {155,  89, 182}, {241, 196,  15}, { 26, 188, 156}
};

static void usar_cor(SDL_Renderer* r, Cor c) {
    SDL_SetRenderDrawColor(r, c.r, c.g, c.b, 255);
}

static void retangulo(SDL_Renderer* r, Cor c, int x, int y, int w, int h) {
    SDL_Rect rc = {x, y, w, h};
    usar_cor(r, c);
    SDL_RenderFillRect(r, &rc);
}

// Elipse preenchida (círculo quando rx == ry), desenhada em linhas horizontais
static void elipse(SDL_Renderer* r, Cor c, int cx, int cy, int rx, int ry) {
    long rx2 = (long)rx * rx, ry2 = (long)ry * ry;
    usar_cor(r, c);
    for (int dy = -ry; dy <= ry; dy++) {
        int dx = 0;
        while ((long)(dx + 1) * (dx + 1) * ry2 + (long)dy * dy * rx2 <= rx2 * ry2) dx++;
        SDL_RenderDrawLine(r, cx - dx, cy + dy, cx + dx, cy + dy);
    }
}

/* ================= FONTE DE BITMAP 3x5 ================= */
static const struct { char c; const char* bits; } FONTE[] = {
    {'0',"111101101101111"}, {'1',"010110010010111"}, {'2',"111001111100111"},
    {'3',"111001111001111"}, {'4',"101101111001001"}, {'5',"111100111001111"},
    {'6',"111100111101111"}, {'7',"111001001001001"}, {'8',"111101111101111"},
    {'9',"111101111001111"}, {'/',"001001010100100"},
    {'A',"010101111101101"}, {'B',"110101110101110"}, {'E',"111100110100111"},
    {'G',"111100101101111"}, {'I',"111010010010111"}, {'M',"101111111101101"},
    {'N',"111101101101101"}, {'O',"111101101101111"}, {'P',"111101111100100"},
    {'R',"110101110101101"}, {'S',"111100111001111"}, {'T',"111010010010010"},
    {'U',"101101101101111"}, {'V',"101101101101010"}, {'W',"101101111111101"},
    {'Y',"101101010010010"},
};

static int largura_texto(const char* t, int esc) {
    return (int)strlen(t) * 4 * esc - esc;
}

static void desenhar_texto(SDL_Renderer* r, const char* t, int x, int y, int esc, Cor cor) {
    for (; *t; t++, x += 4 * esc) {
        for (size_t f = 0; f < sizeof(FONTE) / sizeof(FONTE[0]); f++) {
            if (FONTE[f].c != *t) continue;
            for (int i = 0; i < 15; i++)
                if (FONTE[f].bits[i] == '1')
                    retangulo(r, cor, x + (i % 3) * esc, y + (i / 3) * esc, esc, esc);
            break;
        }
    }
}

/* ================= SPRITES ================= */
// Posição horizontal de uma peça do carro; espelha quando ele anda para a esquerda
static int pos_x_peca(int x, int dir, int px, int pw) {
    return dir == 1 ? x + px : x + CARRO_LARGURA_PX - px - pw;
}

// Carro de lado (90x43 px), com a frente voltada para 'dir'
static void desenhar_carro(SDL_Renderer* r, int x, int y, int dir, Cor cor) {
    const int W = CARRO_LARGURA_PX;
    Cor escura = {(Uint8)(cor.r * 3 / 4), (Uint8)(cor.g * 3 / 4), (Uint8)(cor.b * 3 / 4)};

    retangulo(r, escura, pos_x_peca(x, dir, 16, 50), y + 8, 50, 12);          // cabine
    retangulo(r, COR_VIDRO, pos_x_peca(x, dir, 20, 20), y + 10, 20, 8);       // janela traseira
    retangulo(r, COR_VIDRO, pos_x_peca(x, dir, 42, 20), y + 10, 20, 8);       // janela dianteira
    retangulo(r, cor, x, y + 18, W, 18);                                      // carroceria
    retangulo(r, escura, x, y + 30, W, 3);                                    // friso lateral
    retangulo(r, COR_FAROL, pos_x_peca(x, dir, W - 6, 6), y + 21, 6, 6);      // farol
    retangulo(r, COR_LANTERNA, pos_x_peca(x, dir, 0, 5), y + 21, 5, 6);       // lanterna

    for (int i = 0; i < 2; i++) {                                             // rodas
        int cx = x + (i == 0 ? 18 : W - 18);
        elipse(r, COR_PRETO, cx, y + 36, 7, 7);
        elipse(r, COR_CINZA, cx, y + 36, 3, 3);
    }
}

// Sapinho visto de cima, olhando para frente
static void desenhar_sapo(SDL_Renderer* r, int cx, int cy, int morto) {
    Cor corpo  = morto ? COR_SAPO_MORTO : COR_SAPO;
    Cor patas  = morto ? (Cor){150, 55, 45} : COR_SAPO_ESC;

    // Patas traseiras (grandes) e dianteiras
    elipse(r, patas, cx - 15, cy + 11, 7, 6);
    elipse(r, patas, cx + 15, cy + 11, 7, 6);
    elipse(r, patas, cx - 13, cy - 6, 5, 4);
    elipse(r, patas, cx + 13, cy - 6, 5, 4);

    // Corpo, barriga e cabeça
    elipse(r, corpo, cx, cy + 3, 14, 15);
    elipse(r, morto ? corpo : COR_BARRIGA, cx, cy + 7, 8, 9);
    elipse(r, corpo, cx, cy - 7, 12, 9);

    // Olhos saltados
    for (int lado = -1; lado <= 1; lado += 2) {
        int ex = cx + lado * 8, ey = cy - 14;
        elipse(r, corpo, ex, ey, 6, 6);
        elipse(r, COR_BRANCO, ex, ey, 4, 4);
        if (morto) {
            usar_cor(r, COR_PRETO);
            SDL_RenderDrawLine(r, ex - 3, ey - 3, ex + 3, ey + 3);
            SDL_RenderDrawLine(r, ex - 3, ey + 3, ex + 3, ey - 3);
        } else {
            elipse(r, COR_PRETO, ex, ey - 1, 2, 2);
        }
    }

    // Boquinha
    if (!morto) {
        usar_cor(r, COR_SAPO_ESC);
        SDL_RenderDrawLine(r, cx - 5, cy - 4, cx + 5, cy - 4);
    }
}

/* ================= CENÁRIO, HUD E OVERLAY ================= */
static void desenhar_cenario(SDL_Renderer* r) {
    usar_cor(r, COR_ASFALTO);
    SDL_RenderClear(r);

    retangulo(r, COR_GRAMA,   0, LINHA_CHEGADA * TAM_BLOCO, JANELA_LARGURA, TAM_BLOCO);
    retangulo(r, COR_CALCADA, 0, LINHA_INICIO * TAM_BLOCO, JANELA_LARGURA,
              (ALTURA_GRADE - LINHA_INICIO) * TAM_BLOCO);

    for (int p = 1; p < NUM_PISTAS; p++) {
        int y = (LINHA_PRIMEIRA_PISTA + p) * TAM_BLOCO - 2;
        for (int x = 0; x < JANELA_LARGURA; x += 40)
            retangulo(r, COR_TRACO, x + 8, y, 20, 4);
    }
}

static void desenhar_hud(SDL_Renderer* r) {
    retangulo(r, COR_HUD, 0, LINHA_HUD * TAM_BLOCO, JANELA_LARGURA, TAM_BLOCO);

    // Placar
    char texto[32];
    snprintf(texto, sizeof(texto), "PONTOS %03d/%d", pontuacao, PONTOS_META);
    desenhar_texto(r, texto, 16, 16, 3, COR_BRANCO);

    // Cargas de turbo (estado do semáforo contador)
    int turbos;
    sem_getvalue(&sem_turbo, &turbos);
    int x0 = JANELA_LARGURA - 16 - ((MAX_TURBO - 1) * 36 + 28);
    desenhar_texto(r, "TURBO", x0 - 16 - largura_texto("TURBO", 3), 16, 3, COR_BRANCO);
    for (int i = 0; i < MAX_TURBO; i++)
        retangulo(r, i < turbos ? COR_TURBO : COR_VAZIO, x0 + i * 36, 12, 28, 24);
}

static void desenhar_fim_de_jogo(SDL_Renderer* r) {
    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(r, 0, 0, 0, 160);
    SDL_Rect tela = {0, 0, JANELA_LARGURA, JANELA_ALTURA};
    SDL_RenderFillRect(r, &tela);
    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_NONE);

    const char* titulo = vitoria ? "YOU WIN" : "GAME OVER";
    desenhar_texto(r, titulo, (JANELA_LARGURA - largura_texto(titulo, 8)) / 2,
                   JANELA_ALTURA / 2 - 40, 8, vitoria ? COR_VITORIA : COR_DERROTA);

    char texto[32];
    snprintf(texto, sizeof(texto), "PONTOS %03d", pontuacao);
    desenhar_texto(r, texto, (JANELA_LARGURA - largura_texto(texto, 4)) / 2,
                   JANELA_ALTURA / 2 + 20, 4, COR_BRANCO);
}

// Desenha o quadro inteiro. Deve ser chamada com sem_estado travado.
static void renderizar(SDL_Renderer* r) {
    desenhar_cenario(r);

    for (int p = 0; p < NUM_PISTAS; p++) {
        int y = (LINHA_PRIMEIRA_PISTA + p) * TAM_BLOCO;
        int dir = direcao_da_pista(p);
        for (int x = 0; x < LARGURA_GRADE; x++) {
            int anterior = (x + LARGURA_GRADE - 1) % LARGURA_GRADE;
            if (!mapa_carros[p][x] || mapa_carros[p][anterior]) continue; // só o início de cada carro

            int px = x * TAM_BLOCO + 3;
            desenhar_carro(r, px, y, dir, CORES_CARROS[p]);
            if (x + CARRO_CELULAS > LARGURA_GRADE)  // carro cruzando a borda: parte reaparece à esquerda
                desenhar_carro(r, px - JANELA_LARGURA, y, dir, CORES_CARROS[p]);
        }
    }

    desenhar_sapo(r, jogador_x * TAM_BLOCO + TAM_BLOCO / 2,
                  jogador_y * TAM_BLOCO + TAM_BLOCO / 2, !jogo_ativo && !vitoria);

    desenhar_hud(r);
    if (!jogo_ativo) desenhar_fim_de_jogo(r);

    SDL_RenderPresent(r);
}

/* ================= PROGRAMA PRINCIPAL ================= */
int main(void) {
    pthread_t threads_pistas[NUM_PISTAS];
    pthread_t t_turbo;
    ConfigPista configs[NUM_PISTAS];
    const int velocidades[NUM_PISTAS] = {240000, 170000, 290000, 140000, 200000, 260000};

    // Inicializa semáforos compartilhados entre threads deste processo:
    // sem_estado começa desbloqueado; sem_turbo começa com todas as cargas.
    sem_init(&sem_estado, 0, 1);
    sem_init(&sem_turbo, 0, MAX_TURBO);

    if (SDL_Init(SDL_INIT_VIDEO) < 0) {
        printf("Erro ao iniciar SDL2: %s\n", SDL_GetError());
        return 1;
    }

    SDL_Window* janela = SDL_CreateWindow("Frogger SO - Threads e Semaforos",
                                          SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                                          JANELA_LARGURA, JANELA_ALTURA, SDL_WINDOW_SHOWN);
    if (!janela) {
        printf("Erro ao criar janela: %s\n", SDL_GetError());
        SDL_Quit();
        return 1;
    }

    SDL_Renderer* renderer = SDL_CreateRenderer(janela, -1, SDL_RENDERER_ACCELERATED);
    if (!renderer) renderer = SDL_CreateRenderer(janela, -1, SDL_RENDERER_SOFTWARE);
    if (!renderer) {
        printf("Erro ao criar renderer: %s\n", SDL_GetError());
        SDL_DestroyWindow(janela);
        SDL_Quit();
        return 1;
    }

    // Cada thread recebe sua própria configuração de pista, mantida até o join.
    for (int i = 0; i < NUM_PISTAS; i++) {
        configs[i].id_pista = i;
        configs[i].direcao = direcao_da_pista(i);
        configs[i].velocidade_us = velocidades[i];
        pthread_create(&threads_pistas[i], NULL, thread_pista, &configs[i]);
    }
    // Thread que recarrega o semáforo contador de turbo periodicamente.
    pthread_create(&t_turbo, NULL, thread_recarga_turbo, NULL);

    int ativo = 1;
    while (ativo) {
        SDL_Event evento;
        while (SDL_PollEvent(&evento)) {
            if (evento.type == SDL_QUIT) {
                sem_wait(&sem_estado);
                jogo_ativo = 0;
                sem_post(&sem_estado);
            } else if (evento.type == SDL_KEYDOWN && evento.key.repeat == 0) {
                mover_jogador(evento.key.keysym.sym);
            }
        }

        sem_wait(&sem_estado);
        renderizar(renderer);
        ativo = jogo_ativo;
        sem_post(&sem_estado);

        SDL_Delay(16); // ~60 FPS
    }

    SDL_Delay(1800); // mostra a tela de vitória/derrota antes de fechar

    // Aguarda todas as threads terminarem antes de destruir os semáforos.
    pthread_join(t_turbo, NULL);
    for (int i = 0; i < NUM_PISTAS; i++) pthread_join(threads_pistas[i], NULL);

    printf(vitoria ? "VITORIA! Pontuacao final: %d\n" : "GAME OVER! Pontuacao final: %d\n", pontuacao);

    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(janela);
    SDL_Quit();

    sem_destroy(&sem_estado);
    sem_destroy(&sem_turbo);
    return 0;
}
