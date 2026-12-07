all:
	gcc frogger.c -o frogger -lpthread -lSDL2
run:
	./frogger
run2:
	gcc frogger.c -o "$(HOME)/frogger" -lpthread -lSDL2
	"$(HOME)/frogger"

rm2:
	rm -f $(HOME)/frogger