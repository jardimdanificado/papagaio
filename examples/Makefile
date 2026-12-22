PAPAGAIO = ../papagaio

.PHONY: all test test_scripts test_plugins clean

all: test

test: test_scripts test_plugins
	@echo "All examples tested successfully!"

test_scripts:
	@echo "--- Testing calculator.pap ---"
	$(PAPAGAIO) calculator.pap > /dev/null
	@echo "--- Testing rpg.pap ---"
	$(PAPAGAIO) rpg.pap > /dev/null

test_plugins:
	@echo "--- Building modifiers plugins ---"
	$(MAKE) -C modifiers
	@echo "--- Building tcc plugin ---"
	$(MAKE) -C tcc

clean:
	$(MAKE) -C modifiers clean
	$(MAKE) -C tcc clean
